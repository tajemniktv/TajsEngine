#include "engine/renderer/transport/photon_caustics.h"
#include "engine/renderer/transport/ray_acceleration.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <random>
#include <stdexcept>
#include <unordered_map>

namespace tajs::renderer {
namespace {
using namespace DirectX;

XMFLOAT3 xyz(FXMVECTOR value) {
    XMFLOAT3 result;
    XMStoreFloat3(&result, value);
    return result;
}

float dot(FXMVECTOR a, FXMVECTOR b) { return XMVectorGetX(XMVector3Dot(a, b)); }

float uniform(std::mt19937& rng) {
    // Keep samples strictly inside each stratum.
    return (static_cast<float>(rng() >> 9U) + .5F) * 0x1p-23F;
}

enum class Surface { Blocker, Receiver, Mirror, Glass };

Surface classify(scene::EvaluatedStaticMeshSection const& section) {
    auto const& material = section.material;
    if (material.alpha_blend || material.alpha_cutoff > 0 || material.opacity < 1 || material.unlit || material.null_interface ||
        material.medium_interface || material.hair || material.interface_thin || material.specular_glossiness || material.coat > 0 ||
        material.diffuse_transmission > 0 || material.iridescence > 0 || material.anisotropy > 0 || material.retroreflection > 0 ||
        material.scatter > 0 || material.dispersion > 0 || material.attenuation_distance_m > 0 || material.sheen_color.x > 0 ||
        material.sheen_color.y > 0 || material.sheen_color.z > 0 || material.base_color_texture.image ||
        material.metallic_roughness_texture.image || material.metallic_texture.image || material.transmission_texture.image ||
        material.thickness_texture.image || material.normal_texture.image || material.bump_texture.image ||
        material.specular_texture.image || material.specular_color_texture.image || material.masked_layer || material.masked_layer2 ||
        material.paint_modifiers.image || std::ranges::any_of(section.mesh->vertices, [](auto const& vertex) {
            return vertex.color.x != 1 || vertex.color.y != 1 || vertex.color.z != 1 || vertex.color.w != 1;
        })) {
        return Surface::Blocker;
    }
    if (material.metallic == 0 && material.transmission == 0 && material.interface_ior == 0)
        return Surface::Receiver;
    // Approximate only very narrow microfacet lobes (alpha <= .0036)
    // as delta events. Rough reflection and transmission would need PDFs.
    if (material.roughness <= .06F) {
        if (material.metallic == 1 && material.transmission == 0 && material.interface_ior == 0)
            return Surface::Mirror;
        if (material.metallic == 0 && material.transmission == 1 && (material.interface_ior > 0 || material.thickness_m > 0) &&
            material.specular_factor == 1 && material.specular_color.x == 1 && material.specular_color.y == 1 &&
            material.specular_color.z == 1)
            return Surface::Glass;
    }
    return Surface::Blocker;
}

struct Beam {
    XMVECTOR direction;
    XMVECTOR horizontal;
    XMVECTOR vertical;
    float    left = std::numeric_limits<float>::max();
    float    right = std::numeric_limits<float>::lowest();
    float    bottom = std::numeric_limits<float>::max();
    float    top = std::numeric_limits<float>::lowest();
    float    depth = std::numeric_limits<float>::max();

    explicit Beam(XMFLOAT3 const& to_light) {
        direction = -XMVector3Normalize(XMLoadFloat3(&to_light));
        if (!(dot(direction, direction) > 0))
            throw std::invalid_argument("Caustics require a nonzero directional light direction.");
        auto const axis = std::abs(XMVectorGetY(direction)) < .9F ? XMVectorSet(0, 1, 0, 0) : XMVectorSet(1, 0, 0, 0);
        horizontal = XMVector3Normalize(XMVector3Cross(axis, direction));
        vertical = XMVector3Cross(direction, horizontal);
    }

    void include(scene::EvaluatedStaticMeshSection const& section, bool specular) {
        auto const transform = XMLoadFloat4x4(&section.transform);
        for (auto const& vertex : section.mesh->vertices) {
            auto const point = XMVector3TransformCoord(XMLoadFloat3(&vertex.position), transform);
            // Start upstream of every possible occluder. Only specular
            // geometry needs to occupy the beam's transverse footprint.
            depth = std::min(depth, dot(point, direction));
            if (specular) {
                auto const x = dot(point, horizontal);
                auto const y = dot(point, vertical);
                left = std::min(left, x);
                right = std::max(right, x);
                bottom = std::min(bottom, y);
                top = std::max(top, y);
            }
        }
    }
};

struct Photon {
    XMFLOAT3 position;
    XMFLOAT3 normal;
    XMFLOAT3 flux;
};

struct Cell {
    std::uint32_t section;
    int           x, y, z;
    bool operator==(Cell const&) const = default;
};

struct CellHash {
    std::size_t operator()(Cell const& key) const {
        return key.section ^ (static_cast<unsigned>(key.x) * 73856093U) ^ (static_cast<unsigned>(key.y) * 19349663U) ^
               (static_cast<unsigned>(key.z) * 83492791U);
    }
};

struct Bucket {
    std::vector<Photon> samples;
    unsigned            count = 0;
};

class PhotonGrid {
public:
    explicit PhotonGrid(float radius, std::uint32_t seed) : radius_(radius), rng_(seed) {}

    void deposit(unsigned section, Photon photon) {
        // Bound gather work even at a point focus. Keep a uniform reservoir
        // per cell, compensating for inclusion probability when gathering.
        auto& bucket = cells_[cell(section, photon.position)];
        ++bucket.count;
        // A 128² beam over a 2 m square has 256 photons per 25 cm
        // cell even before focusing. Keep both incident strips intact.
        constexpr unsigned samples_per_cell = 512;
        if (bucket.count <= samples_per_cell) {
            bucket.samples.push_back(photon);
        } else {
            auto const index = (static_cast<std::uint64_t>(rng_()) * bucket.count) >> 32U;
            if (index < bucket.samples.size())
                bucket.samples[index] = photon;
        }
    }

    XMVECTOR gather(unsigned section, FXMVECTOR position, FXMVECTOR normal) const {
        Cell const  center = cell(section, xyz(position));
        XMVECTOR    flux = XMVectorZero();
        float const radius_squared = radius_ * radius_;
        for (int z = center.z - 1; z <= center.z + 1; ++z)
            for (int y = center.y - 1; y <= center.y + 1; ++y)
                for (int x = center.x - 1; x <= center.x + 1; ++x) {
                    auto const found = cells_.find({section, x, y, z});
                    if (found == cells_.end())
                        continue;
                    auto const& bucket = found->second;
                    float const correction = static_cast<float>(bucket.count) / static_cast<float>(bucket.samples.size());
                    for (auto const& photon : bucket.samples) {
                        auto const  delta = XMLoadFloat3(&photon.position) - position;
                        float const d2 = dot(delta, delta);
                        if (d2 < radius_squared && std::abs(dot(delta, normal)) <= .1F * radius_ &&
                            dot(normal, XMLoadFloat3(&photon.normal)) > .95F) {
                            flux += XMLoadFloat3(&photon.flux) * ((1.F - d2 / radius_squared) * correction);
                        }
                    }
                }
        // Integral of (1 - d^2 / r^2) over a planar disk is pi r^2 / 2.
        return flux * (2.F / (XM_PI * radius_squared));
    }

private:
    Cell cell(unsigned section, XMFLOAT3 point) const {
        auto const coordinate = [this](float value) {
            float const index = std::floor(value / radius_);
            if (!(std::abs(index) < 1.e9F))
                throw std::invalid_argument("Caustic gather radius is too small for the scene coordinates.");
            return static_cast<int>(index);
        };
        return {section, coordinate(point.x), coordinate(point.y), coordinate(point.z)};
    }

    float                                      radius_;
    std::mt19937                               rng_;
    std::unordered_map<Cell, Bucket, CellHash> cells_;
};

// Orient both sides toward the incident ray. The ray always starts in air,
// so closed, non-overlapping glass shells also work with mirrored transforms.
XMVECTOR hit_normal(RayAcceleration const& rays, RayHit const& hit, FXMVECTOR direction) {
    auto const& triangle = rays.triangle(hit);
    auto const  a = XMLoadFloat3(&triangle.a);
    auto const  local = XMVector3Cross(XMLoadFloat3(&triangle.b) - a, XMLoadFloat3(&triangle.c) - a);
    auto const  transform = XMMatrixTranspose(XMLoadFloat4x4(&rays.instances()[hit.instance].world_to_local));
    auto const  normal = XMVector3Normalize(XMVector3TransformNormal(local, transform));
    return dot(normal, direction) > 0 ? -normal : normal;
}

// Fresnel roulette samples flux, so a transmitted photon carries no
// radiance-mode eta-squared factor. Total internal reflection is deterministic.
bool transmit(XMVECTOR& direction, FXMVECTOR normal, float eta, std::mt19937& rng) {
    float const cosine = std::clamp(-dot(direction, normal), 0.F, 1.F);
    float const sine_squared = eta * eta * (1.F - cosine * cosine);
    if (sine_squared >= 1)
        return false;
    float const transmitted = std::sqrt(1.F - sine_squared);
    float const s = (eta * cosine - transmitted) / (eta * cosine + transmitted);
    float const p = (cosine - eta * transmitted) / (cosine + eta * transmitted);
    if (uniform(rng) < .5F * (s * s + p * p))
        return false;
    direction = XMVector3Normalize(direction * eta + normal * (eta * cosine - transmitted));
    return true;
}

struct Transport {
    scene::RenderWorldSnapshot const& world;
    CausticSettings const&            settings;
    CausticCapture&                   result;
    RayAcceleration                   rays;
    std::vector<Surface>              surfaces;
    PhotonGrid                        grid;
    std::mt19937                      rng;

    Transport(scene::RenderWorldSnapshot const& scene, CausticSettings const& options, CausticCapture& capture)
        : world(scene), settings(options), result(capture), grid(options.radius_m, options.seed ^ 0x2ba6cdaaU), rng(options.seed) {}

    void prepare(Beam& beam) {
        std::unordered_map<assets::MeshAsset const*, std::shared_ptr<RayBlas const>> cache;
        std::vector<RayInstanceInput>                                                inputs;
        for (auto const& section : world.sections) {
            if (!section.mesh || section.mesh->indices.empty() || section.mesh->topology != assets::MeshTopology::Triangles)
                throw std::invalid_argument("Caustics require triangle geometry for all visible sections.");
            auto& blas = cache[section.mesh.get()];
            if (!blas)
                blas = build_ray_blas(section.mesh->vertices, section.mesh->indices);
            inputs.push_back({.blas = blas, .local_to_world = section.transform});
            auto const surface = classify(section);
            surfaces.push_back(surface);
            bool const specular = surface == Surface::Mirror || surface == Surface::Glass;
            if (specular)
                ++result.specular_sections;
            else if (surface == Surface::Receiver)
                ++result.receiver_sections;
            else
                ++result.unsupported_sections;
            beam.include(section, specular);
        }
        rays.set_instances(inputs);
    }

    void trace(XMVECTOR origin, XMVECTOR direction, XMVECTOR flux) {
        std::optional<unsigned> inside;
        for (unsigned events = 0;; ++events) {
            auto const hit = rays.trace_nearest({.origin = xyz(origin), .direction = xyz(direction), .minimum = .0001F});
            if (!hit)
                return;
            unsigned const row = hit->instance;
            auto const     surface = surfaces[row];
            if (surface == Surface::Blocker || (inside && row != *inside)) {
                ++result.unsupported_paths;
                return;
            }
            origin += direction * hit->distance;
            auto const normal = hit_normal(rays, *hit, direction);
            if (surface == Surface::Receiver) {
                if (events > 0) {
                    auto const power = xyz(flux);
                    grid.deposit(row, {xyz(origin), xyz(normal), power});
                    ++result.deposited;
                    result.deposited_flux[0] += power.x;
                    result.deposited_flux[1] += power.y;
                    result.deposited_flux[2] += power.z;
                }
                return;
            }
            if (events == settings.max_specular_events) {
                ++result.truncated;
                return;
            }
            auto const& material = world.sections[row].material;
            auto const  tint = XMVectorSaturate(XMLoadFloat3(&material.base_color));
            if (surface == Surface::Glass) {
                float const ior = material.interface_ior > 0 ? material.interface_ior : material.index_of_refraction;
                if (transmit(direction, normal, inside ? ior : 1.F / ior, rng)) {
                    if (inside) {
                        inside.reset();
                    } else {
                        flux *= tint;
                        inside = row;
                    }
                    continue;
                }
            } else {
                flux *= tint;
            }
            direction = XMVector3Normalize(XMVector3Reflect(direction, normal));
        }
    }

    void emit(Beam const& beam, scene::EvaluatedLightProperties const& source) {
        if (!result.specular_sections || !result.receiver_sections || beam.left >= beam.right || beam.bottom >= beam.top)
            return;
        unsigned const side = settings.photons_per_axis;
        result.launched = side * side;
        float const area = (beam.right - beam.left) * (beam.top - beam.bottom);
        auto const  total = XMLoadFloat3(&source.color) * (source.intensity * area);
        if (XMVector3IsInfinite(total) || XMVector3IsNaN(total))
            throw std::invalid_argument("Caustic source flux is not finite.");
        result.launched_flux = {XMVectorGetX(total), XMVectorGetY(total), XMVectorGetZ(total)};
        auto const flux = total / static_cast<float>(result.launched);
        for (unsigned y = 0; y < side; ++y)
            for (unsigned x = 0; x < side; ++x) {
                float const u = (static_cast<float>(x) + uniform(rng)) / static_cast<float>(side);
                float const v = (static_cast<float>(y) + uniform(rng)) / static_cast<float>(side);
                auto const  origin = beam.horizontal * std::lerp(beam.left, beam.right, u) +
                                     beam.vertical * std::lerp(beam.bottom, beam.top, v) + beam.direction * (beam.depth - 1.F);
                trace(origin, beam.direction, flux);
            }
    }

    void resolve() const {
        auto const& camera = world.camera;
        float const aspect = static_cast<float>(settings.width) / static_cast<float>(settings.height);
        auto const  inverse = XMMatrixInverse(nullptr, camera.view() * camera.projection(aspect));
        for (unsigned y = 0; y < settings.height; ++y)
            for (unsigned x = 0; x < settings.width; ++x) {
                float const u = (2.F * static_cast<float>(x) + 1.F) / static_cast<float>(settings.width) - 1.F;
                float const v = 1.F - (2.F * static_cast<float>(y) + 1.F) / static_cast<float>(settings.height);
                auto const  origin = XMVector3TransformCoord(XMVectorSet(u, v, 0, 1), inverse);
                auto const  middle = XMVector3TransformCoord(XMVectorSet(u, v, .5F, 1), inverse);
                auto const  direction = XMVector3Normalize(middle - origin);
                RayQuery    query{.origin = xyz(origin), .direction = xyz(direction)};
                if (camera.far_distance_m > 0)
                    query.maximum = (camera.far_distance_m - camera.near_distance_m) / dot(direction, camera.forward());
                auto const hit = rays.trace_nearest(query);
                if (!hit || surfaces[hit->instance] != Surface::Receiver)
                    continue;
                auto const normal = hit_normal(rays, *hit, direction);
                auto const irradiance = grid.gather(hit->instance, origin + direction * hit->distance, normal);
                auto const albedo = XMVectorSaturate(XMLoadFloat3(&world.sections[hit->instance].material.base_color));
                auto const radiance = xyz(irradiance * albedo * (1.F / XM_PI));
                auto const pixel = (static_cast<std::size_t>(y) * settings.width + x) * 4U;
                result.image.pixels[pixel] = radiance.x;
                result.image.pixels[pixel + 1] = radiance.y;
                result.image.pixels[pixel + 2] = radiance.z;
            }
    }
};
} // namespace

CausticCapture capture_photon_caustics(scene::RenderWorldSnapshot const& world, CausticSettings const& settings) {
    if (!settings.width || !settings.height || settings.width > 4096 || settings.height > 4096 ||
        settings.width * settings.height > 4194304U || !settings.photons_per_axis || settings.photons_per_axis > 512 ||
        !settings.max_specular_events || settings.max_specular_events > 12 || !(settings.radius_m >= .001F && settings.radius_m <= 100.F))
        throw std::invalid_argument("Caustic capture exceeds the image, photon count, event or radius limits.");
    auto const light = std::ranges::find_if(
        world.lights, [](auto const& item) { return item.kind == scene::LightKind::Directional && item.properties.intensity > 0; });
    if (light == world.lights.end())
        throw std::invalid_argument("Caustics require an active directional light.");
    if (!world.excluded_cells.empty())
        throw std::invalid_argument("Caustics require fully resident geometry. Some scene cells are excluded.");

    CausticCapture result;
    result.light = light->entity;
    result.image.width = settings.width;
    result.image.height = settings.height;
    result.image.pixels.resize(static_cast<std::size_t>(settings.width) * settings.height * 4U);
    for (std::size_t i = 3; i < result.image.pixels.size(); i += 4)
        result.image.pixels[i] = 1;
    Transport transport(world, settings, result);
    Beam      beam(light->properties.direction);
    transport.prepare(beam);
    transport.emit(beam, light->properties);
    if (result.deposited)
        transport.resolve();
    return result;
}
} // namespace tajs::renderer
