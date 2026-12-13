#include "engine/core/diagnostics/diagnostics.h"
#include "engine/scene/render_world.h"
#include "engine/scene/world_cells.h"
#include "engine/scene/terrain_proxy.h"

#include "engine/assets/material_edit.h"
#include "engine/platform/hdr_image.h"
#include "engine/scene/document_validation.h"
#include "engine/scene/scene_instances.h"
#include "engine/scene/animation.h"
#include "engine/scene/cloth.h"
#include "engine/scene/particles.h"
#include "engine/scene/sky_bake_queue.h"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <numbers>
#include <unordered_map>
#include <stdexcept>
#include <utility>

namespace tajs::scene {
struct RenderCellSource {
    WorldCellIndex                          index;
    std::vector<EvaluatedStaticMeshSection> sections;
    std::vector<EvaluatedLight>             lights;
    TerrainProxyIndex                       proxies;
};
std::span<EvaluatedStaticMeshSection const> render_cell_sections(RenderCellSource const& source) { return source.sections; }

bool stream_render_cells(RenderWorldSnapshot& world, DirectX::XMFLOAT3 focus, std::size_t budget_bytes) {
    if (!world.cell_source) {
        return false;
    }
    auto const            selection = world.cell_source->index.select(focus, budget_bytes);
    std::vector<EntityId> excluded(selection.excluded.begin(), selection.excluded.end());
    std::ranges::sort(excluded);
    std::vector<EntityId> proxies;
    std::size_t           proxy_bytes = 0;
    float                 proxy_error = 0;
    auto const&           candidates = world.cell_source->proxies;
    if (world.terrain_cell_proxies && selection.resident_cells != 0) {
        for (auto id : selection.distant_cells) {
            auto const it = candidates.find(id);
            if (it != candidates.end() && it->second.bytes() <= budget_bytes - selection.resident_bytes - proxy_bytes) {
                proxies.push_back(id);
                proxy_bytes += it->second.bytes();
                proxy_error = std::max(proxy_error, it->second.maximum_error_m);
            }
        }
        std::ranges::sort(proxies);
    }
    auto const publish_usage = [&] {
        world.resident_terrain_bytes = selection.terrain_bytes;
        world.resident_cell_bytes = selection.resident_bytes + proxy_bytes;
        world.resident_cell_count = selection.resident_cells;
        world.resident_proxy_bytes = proxy_bytes;
        world.proxy_maximum_error_m = proxy_error;
    };
    if (excluded == world.excluded_cells && proxies == world.proxy_cells) {
        publish_usage();
        return false;
    }
    std::vector<EvaluatedStaticMeshSection> next;
    for (auto const& section : world.cell_source->sections) {
        if (selection.contains(section.foliage_owner ? section.foliage_owner : section.id)) {
            next.push_back(section);
        }
    }
    for (auto id : proxies) {
        next.push_back(build_terrain_proxy(candidates.at(id), world.cell_source->sections));
    }
    auto lights = world.cell_source->lights;
    // Directional lights drive the scene-wide sky even when parented to a region.
    std::erase_if(lights, [&](auto const& light) { return light.kind != LightKind::Directional && !selection.contains(light.entity); });
    publish_usage();
    world.sections = std::move(next);
    world.lights = std::move(lights);
    world.excluded_cells = std::move(excluded);
    world.proxy_cells = std::move(proxies);
    return true;
}
bool stream_render_cells(RenderWorldSnapshot& world, DirectX::XMFLOAT3 focus) {
    return stream_render_cells(world, focus, default_world_cell_budget);
}

namespace {
using namespace DirectX;

using Direction = std::array<double, 3>;

double radians(double const degrees) { return std::remainder(degrees, 360.0) * std::numbers::pi / 180.0; }

Direction horizontal_direction(double const longitude, double const latitude, double const tilt, double const sidereal,
                               double const observer_latitude) {
    double const x = std::cos(longitude) * std::cos(latitude);
    double const y = std::sin(longitude) * std::cos(latitude);
    double const z = std::sin(latitude);
    double const equatorial_y = y * std::cos(tilt) - z * std::sin(tilt);
    double const equatorial_z = y * std::sin(tilt) + z * std::cos(tilt);
    double const meridian = x * std::cos(sidereal) + equatorial_y * std::sin(sidereal);
    return {-x * std::sin(sidereal) + equatorial_y * std::cos(sidereal),
            meridian * std::cos(observer_latitude) + equatorial_z * std::sin(observer_latitude),
            -meridian * std::sin(observer_latitude) + equatorial_z * std::cos(observer_latitude)};
}

struct LunarOrbit {
    double longitude;
    double latitude;
    double distance_earth_radii;
};

LunarOrbit lunar_orbit(double const days_j2000, double const sun_mean_longitude, double const sun_mean_anomaly) {
    // Low-precision orbital elements and lunar perturbations from Schlyter's sections 4 and 9.
    // https://stjarnhimlen.se/comp/ppcomp.html
    double const     days = days_j2000 + 1.5; // Epoch 1999-12-31 00:00 UT.
    double const     node = radians(125.1228 - 0.0529538083 * days);
    double const     periapsis = radians(318.0634 + 0.1643573223 * days);
    double const     mean_anomaly = radians(115.3654 + 13.0649929509 * days);
    double const     inclination = radians(5.1454);
    constexpr double eccentricity = 0.054900;
    double           eccentric_anomaly = mean_anomaly;
    for (unsigned iteration = 0; iteration < 3; ++iteration) {
        eccentric_anomaly -= (eccentric_anomaly - eccentricity * std::sin(eccentric_anomaly) - mean_anomaly) /
                             (1.0 - eccentricity * std::cos(eccentric_anomaly));
    }
    double const x = std::cos(eccentric_anomaly) - eccentricity;
    double const y = std::sqrt(1.0 - eccentricity * eccentricity) * std::sin(eccentric_anomaly);
    double const argument = std::atan2(y, x) + periapsis;
    double const mean_longitude = mean_anomaly + periapsis + node;
    double const elongation = mean_longitude - sun_mean_longitude;
    double const latitude_argument = mean_longitude - node;
    double const longitude_correction = -1.274 * std::sin(mean_anomaly - 2.0 * elongation) + 0.658 * std::sin(2.0 * elongation) -
                                        0.186 * std::sin(sun_mean_anomaly) - 0.059 * std::sin(2.0 * (mean_anomaly - elongation)) -
                                        0.057 * std::sin(mean_anomaly - 2.0 * elongation + sun_mean_anomaly) +
                                        0.053 * std::sin(mean_anomaly + 2.0 * elongation);
    return {.longitude = node + std::atan2(std::sin(argument) * std::cos(inclination), std::cos(argument)) + radians(longitude_correction),
            .latitude = std::asin(std::sin(argument) * std::sin(inclination)) +
                        radians(-0.173 * std::sin(latitude_argument - 2.0 * elongation) -
                                0.055 * std::sin(mean_anomaly - latitude_argument - 2.0 * elongation) -
                                0.046 * std::sin(mean_anomaly + latitude_argument - 2.0 * elongation)),
            .distance_earth_radii =
                60.2666 * std::hypot(x, y) - 0.58 * std::cos(mean_anomaly - 2.0 * elongation) - 0.46 * std::cos(2.0 * elongation)};
}

std::array<float, 3> float_direction(Direction const& direction) {
    return {static_cast<float>(direction[0]), static_cast<float>(direction[1]), static_cast<float>(direction[2])};
}

float altitude_fade(float const altitude_sine, float const upper, float const lower = 0.F) {
    float const t = std::clamp((altitude_sine - lower) / (upper - lower), 0.F, 1.F);
    return t * t * (3.F - 2.F * t);
}

void apply_celestial_lights(RenderWorldSnapshot& world, EntityId const sun_entity) {
    auto const& sky = *world.environment.celestial;
    auto const  set_light = [](EvaluatedLightProperties& light, assets::ProceduralSkySun const& source, float const direct_illuminance) {
        light.direction = {source.direction[0], source.direction[1], source.direction[2]};
        light.color = {source.color[0], source.color[1], source.color[2]};
        light.intensity = direct_illuminance;
    };
    auto const add_light = [&](assets::ProceduralSkySun const& source, float const direct_illuminance) {
        if (direct_illuminance > 0) {
            EvaluatedLight light{.kind = LightKind::Directional, .properties = {}};
            set_light(light.properties, source, direct_illuminance);
            world.lights.push_back(light);
        }
    };
    auto const sun = std::ranges::find(world.lights, sun_entity, &EvaluatedLight::entity);
    if (sun != world.lights.end()) {
        set_light(sun->properties, sky.sun, sky.sun_direct_illuminance);
    } else if (sun_entity == 0U) {
        add_light(sky.sun, sky.sun_direct_illuminance);
    }
    add_light(sky.moon, sky.moon_direct_illuminance);
}

struct ResolvedPrimitive {
    assets::StaticMeshPrimitive const*                primitive = nullptr;
    assets::SurfaceMaterial const*                    material = nullptr;
    assets::AssetId                                   material_id;
    float                                             terrain_lod_error_pixels = 0;
    std::shared_ptr<assets::MaskedSurfaceLayer const> paint{};
    std::shared_ptr<assets::MaskedSurfaceLayer const> paint2{};
    assets::TextureBinding                            modifiers{};
};

using ResolvedMaterials = std::unordered_map<assets::AssetId, assets::SurfaceMaterial, assets::AssetIdHash>;

std::vector<ResolvedPrimitive> resolve_scene_mesh(EntityId entity, StaticMeshComponent const& component,
                                                  assets::AssetDatabase const& database, ResolvedMaterials& materials,
                                                  assets::StaticMeshAsset const* local = nullptr) {
    auto const                                        placement = resolve_static_mesh_placement(entity, component, database, local);
    std::shared_ptr<assets::MaskedSurfaceLayer const> paint;
    auto const resolve_paint = [&](assets::PaintedMeshSurface const* authored) -> std::shared_ptr<assets::MaskedSurfaceLayer const> {
        if (authored && authored->mask) {
            auto const  material = database.resolve_material(authored->material);
            float const columns = static_cast<float>(authored->columns), rows = static_cast<float>(authored->rows);
            return std::make_shared<assets::MaskedSurfaceLayer const>(assets::MaskedSurfaceLayer{
                .mask = {.image = authored->mask,
                         .texcoord = 1U,
                         .address_u = assets::TextureAddress::Clamp,
                         .address_v = assets::TextureAddress::Clamp,
                         .color_space = assets::TextureColorSpace::Linear,
                         .generate_mips = false,
                         .transform = {.offset = {.5F / columns, .5F / rows}, .scale = {1.F - 1.F / columns, 1.F - 1.F / rows}}},
                .color_map = material.base_color_texture,
                .metallic_roughness_map = material.metallic_roughness_texture,
                .normal_map = material.normal_texture,
                .color = material.base_color,
                .roughness = material.roughness,
                .metallic = material.metallic,
                .normal_scale = material.normal_scale});
        }
        return {};
    };
    paint = resolve_paint(placement.mesh.paint ? &*placement.mesh.paint : nullptr);
    auto const             paint2 = resolve_paint(placement.mesh.paint_layers.empty() ? nullptr : &placement.mesh.paint_layers.front());
    assets::TextureBinding modifiers;
    if (auto const& authored = placement.mesh.paint_modifiers; authored && authored->image) {
        float const columns = static_cast<float>(authored->columns), rows = static_cast<float>(authored->rows);
        modifiers = {.image = authored->image,
                     .texcoord = 1U,
                     .address_u = assets::TextureAddress::Clamp,
                     .address_v = assets::TextureAddress::Clamp,
                     .color_space = assets::TextureColorSpace::Linear,
                     .generate_mips = false,
                     .transform = {.offset = {.5F / columns, .5F / rows}, .scale = {1.F - 1.F / columns, 1.F - 1.F / rows}}};
    }
    std::vector<ResolvedPrimitive> result;
    result.reserve(placement.mesh.primitives.size());
    for (auto const& primitive : placement.mesh.primitives) {
        auto const id = placement.materials.at(primitive.slot);
        auto const [material, fresh] = materials.try_emplace(id);
        if (fresh && id) {
            material->second = database.resolve_material(id);
        }
        assets::validate_material_geometry(*primitive.mesh, material->second);
        result.push_back({.primitive = &primitive,
                          .material = &material->second,
                          .material_id = id,
                          .terrain_lod_error_pixels = placement.mesh.terrain ? placement.mesh.terrain->lod_error_pixels : 0.0F,
                          .paint = paint,
                          .paint2 = paint2,
                          .modifiers = modifiers});
    }
    return result;
}

void add_section(RenderWorldSnapshot& world, EvaluatedStaticMeshSection section) {
    if (!section.mesh || section.mesh->indices.empty()) {
        throw std::invalid_argument("A mesh placement needs triangle geometry.");
    }
    if (world.sections.empty()) {
        world.bounds = section.bounds;
    } else {
        XMStoreFloat3(&world.bounds.min, XMVectorMin(XMLoadFloat3(&world.bounds.min), XMLoadFloat3(&section.bounds.min)));
        XMStoreFloat3(&world.bounds.max, XMVectorMax(XMLoadFloat3(&world.bounds.max), XMLoadFloat3(&section.bounds.max)));
    }
    world.sections.push_back(std::move(section));
}

void extract_geometry(RenderWorldSnapshot& world, EntityId entity, StaticMeshComponent const& component, FXMMATRIX node_transform,
                      std::vector<ResolvedPrimitive> const& primitives, EntityTransforms const& transforms, AnimationSystem* animation,
                      EntityId foliage_owner = 0) {
    if (!component.visible) {
        return;
    }
    auto const determinant = XMVectorGetX(XMMatrixDeterminant(node_transform));
    bool const world_space = animation && (determinant == 0 || !std::isfinite(determinant));
    auto const transform = world_space ? XMMatrixIdentity() : node_transform;
    XMFLOAT4X4 placement{};
    XMStoreFloat4x4(&placement, transform);
    unsigned section = 0U;
    for (auto const& resolved : primitives) {
        auto const& primitive = *resolved.primitive;
        auto const  index = section++;
        if (primitive.terrain_lods && primitive.mesh->indices.empty()) {
            continue;
        }
        auto mesh = animation ? animation->mesh(entity, index, primitive.mesh, transforms, world_space) : primitive.mesh;
        auto material = animation ? animation->material(entity, resolved.material_id, *resolved.material) : *resolved.material;
        if (resolved.paint) {
            material.masked_layer = *resolved.paint;
        }
        if (resolved.paint2)
            material.masked_layer2 = *resolved.paint2;
        material.paint_modifiers = resolved.modifiers;
        add_section(world, {.mesh = mesh,
                            .transform = placement,
                            .material = std::move(material),
                            .bounds = mesh_bounds(*mesh, transform, mesh == primitive.mesh && primitive.cylindrical_bounds),
                            .id = entity,
                            .primitive = index,
                            .authored_outward_normals = primitive.authored_outward_normals,
                            .casts_shadows = component.casts_shadows,
                            .terrain_lods = mesh == primitive.mesh ? primitive.terrain_lods : nullptr,
                            .terrain_lod_error_pixels = resolved.terrain_lod_error_pixels,
                            .foliage_owner = foliage_owner});
    }
}

void extract_foliage(RenderWorldSnapshot& world, SceneDocument const& document, EntityTransforms const& transforms,
                     assets::AssetDatabase const& database) {
    ResolvedMaterials                                                                        materials;
    std::unordered_map<assets::AssetId, std::vector<ResolvedPrimitive>, assets::AssetIdHash> meshes;
    for (auto const& instance : document.foliage) {
        auto const* placement = geometry_component(document, instance.terrain);
        if (!placement || !placement->visible || !entity_visible(document, instance.terrain)) {
            continue;
        }
        auto const* asset = entity_mesh(document, database, instance.terrain);
        if (!asset || !asset->terrain) {
            continue;
        }
        auto const height = terrain_surface_height(*asset->terrain, instance.x_m, instance.z_m);
        auto const owner = transforms.index(instance.terrain);
        if (!height || !owner) {
            continue;
        }
        StaticMeshComponent const component{.mesh = instance.mesh, .casts_shadows = placement->casts_shadows, .collision_enabled = false};
        auto const [mesh, fresh] = meshes.try_emplace(instance.mesh);
        if (fresh) {
            mesh->second = resolve_scene_mesh(instance.id, component, database, materials);
        }
        auto const transform = XMMatrixScaling(instance.scale, instance.scale, instance.scale) * XMMatrixRotationY(instance.yaw) *
                               XMMatrixTranslation(instance.x_m, *height, instance.z_m) * transforms.world(*owner);
        extract_geometry(world, instance.id, component, transform, mesh->second, transforms, nullptr, instance.terrain);
    }
}

void extract_light(RenderWorldSnapshot& world, EntityId entity, LightComponent const& component, EntityTransforms const& transforms,
                   std::size_t const index) {
    auto const               kind = component.kind;
    EvaluatedLightProperties light{component.properties};
    if (kind == LightKind::Spot || kind == LightKind::Directional) {
        auto const direction = direction_orientation(transforms.world(index)).r[2];
        XMStoreFloat3(&light.direction, XMVector3Normalize(direction) * (kind == LightKind::Directional ? -1.0F : 1.0F));
    }
    world.lights.push_back({.entity = entity, .kind = kind, .position = transforms.position(index), .properties = light});
}
} // namespace

CelestialSky evaluate_sky_clock(SkyClock const& clock) {
    Environment environment;
    environment.sky_clock = clock;
    validate_environment(environment);
    auto const   civil_day = sky_clock_days(clock.date);
    double const days = static_cast<double>(civil_day - sky_clock_days(20000101U)) - 0.5 +
                        (static_cast<double>(clock.hours) - clock.utc_offset_hours) / 24.0;
    // USNO approximate solar coordinates and Greenwich mean sidereal time.
    // https://aa.usno.navy.mil/faq/sun_approx and https://aa.usno.navy.mil/faq/GAST
    double const mean_anomaly = radians(357.529 + 0.98560028 * days);
    double const mean_longitude = radians(280.459 + 0.98564736 * days);
    double const sun_longitude = mean_longitude + radians(1.915 * std::sin(mean_anomaly) + 0.020 * std::sin(2.0 * mean_anomaly));
    double const tilt = radians(23.439 - 0.00000036 * days);
    double const sidereal = radians(280.460625 + 360.985647366 * days + clock.longitude_degrees);
    double const latitude = radians(clock.latitude_degrees);
    auto const   sun = horizontal_direction(sun_longitude, 0.0, tilt, sidereal, latitude);
    auto const   orbit = lunar_orbit(days, mean_longitude, mean_anomaly);
    auto         moon = horizontal_direction(orbit.longitude, orbit.latitude, tilt, sidereal, latitude);
    float const  moon_phase =
        static_cast<float>(0.5 * (1.0 - std::clamp(std::cos(orbit.latitude) * std::cos(orbit.longitude - sun_longitude), -1.0, 1.0)));
    moon[1] -= 1.0 / orbit.distance_earth_radii; // Observer parallax.
    double const moon_length = std::hypot(moon[0], moon[1], moon[2]);
    for (auto& component : moon) {
        component /= moon_length;
    }
    float const sun_height = static_cast<float>(sun[1]);
    float const warm = altitude_fade(sun_height, 0.3F, -0.02F);
    float const lunar_source = clock.moon_lux * moon_phase;
    return {.sun = {.direction = float_direction(sun),
                    .color = {1.F, std::lerp(.42F, 1.F, warm), std::lerp(.17F, 1.F, warm)},
                    .illuminance = clock.sun_lux},
            .moon = {.direction = float_direction(moon), .color = {.74F, .85F, 1.F}, .illuminance = lunar_source},
            .sun_direct_illuminance = clock.sun_lux * altitude_fade(sun_height, .15F),
            .moon_direct_illuminance = lunar_source * altitude_fade(static_cast<float>(moon[1]), .17F),
            .moon_phase = moon_phase,
            .hours = clock.hours,
            .date = clock.date,
            .elapsed_hours = static_cast<double>(civil_day - sky_clock_days(SkyClock{}.date)) * 24.0 + clock.hours};
}

namespace {
void extract_graph(RenderWorldSnapshot& world, EntityWorld const& document, EntityTransforms const& transforms,
                   assets::AssetDatabase const& database, AnimationSystem* animation, std::chrono::nanoseconds particle_time = {},
                   std::span<ClothPose const> cloth = {}, ParticleExtraction particles = ParticleExtraction::Sections) {
    world.sections.reserve(document.registry().count<StaticMeshComponent>() + document.registry().count<TerrainComponent>());
    world.lights.reserve(document.registry().count<LightComponent>());
    ResolvedMaterials                                                                        materials;
    std::unordered_map<assets::AssetId, std::vector<ResolvedPrimitive>, assets::AssetIdHash> shared_meshes;
    auto const extract = [&](EntityId entity, StaticMeshComponent const& component, assets::StaticMeshAsset const* local) {
        if (!entity_visible(document, entity)) {
            return;
        }
        auto const index = transforms.index(entity).value();
        if (!local && component.materials.empty()) {
            auto [entry, fresh] = shared_meshes.try_emplace(component.mesh);
            if (fresh) {
                entry->second = resolve_scene_mesh(entity, component, database, materials);
            }
            extract_geometry(world, entity, component, transforms.world(index), entry->second, transforms, animation);
        } else {
            extract_geometry(world, entity, component, transforms.world(index),
                             resolve_scene_mesh(entity, component, database, materials, local), transforms, animation);
        }
    };
    document.each<StaticMeshComponent>([&](EntityId entity, StaticMeshComponent const& component) { extract(entity, component, nullptr); });
    document.each<TerrainComponent>(
        [&](EntityId entity, TerrainComponent const& terrain) { extract(entity, terrain.surface, terrain.local.get()); });
    document.each<LightComponent>([&](EntityId entity, LightComponent const& component) {
        if (!entity_visible(document, entity)) {
            return;
        }
        extract_light(world, entity, component, transforms, transforms.index(entity).value());
    });
    if (document.registry().count<ClothPanelComponent>()) {
        std::vector<ClothPose> rest;
        if (cloth.empty()) {
            rest = rest_cloth_panels(document, transforms);
            cloth = rest;
        }
        for (auto const& pose : cloth) {
            if (entity_visible(document, pose.entity)) {
                add_section(world, cloth_section(pose));
            }
        }
    }
    // Admit particles in document order so sparse-pool churn cannot change
    // which emitters receive the remaining world budget.
    if (document.registry().count<ParticleEmitterComponent>()) {
        std::size_t remaining = particle_world_limit;
        for (auto const entity : document.entities()) {
            if (!remaining) {
                break;
            }
            auto const* emitter = document.try_get<ParticleEmitterComponent>(entity);
            if (emitter && emitter->rate && entity_visible(document, entity)) {
                auto const placement = transforms.world(transforms.index(entity).value());
                if (particles == ParticleExtraction::Compact && world.sections.empty() &&
                    document.registry().count<ParticleEmitterComponent>() == 1U) {
                    auto batch = particle_batch(entity, *emitter, placement, particle_time, remaining);
                    if (batch.count) {
                        world.bounds = particle_bounds(batch);
                        world.particle_batch = std::make_shared<ParticleBatch const>(std::move(batch));
                    }
                    break;
                }
                for (auto& particle : evaluate_particles(entity, *emitter, placement, particle_time, remaining)) {
                    add_section(world, std::move(particle));
                    --remaining;
                }
            }
        }
    }
    // Sparse pools swap rows on removal. Publication order must remain independent
    // of that history: instance diffs and the local-shadow budget use stable ordering.
    auto const section_order = [&](EvaluatedStaticMeshSection const& section) {
        return std::pair{document.index(section.id).value(), section.primitive};
    };
    auto const light_order = [&](EvaluatedLight const& light) { return document.index(light.entity).value(); };
    if (!std::ranges::is_sorted(world.sections, {}, section_order)) {
        std::ranges::sort(world.sections, {}, section_order);
    }
    if (!std::ranges::is_sorted(world.lights, {}, light_order)) {
        std::ranges::sort(world.lights, {}, light_order);
    }
    for (auto const id : document.entities()) {
        validate_entity_asset_types(document, id, database);
    }
}
} // namespace

namespace {
assets::ProceduralSkySun environment_light(assets::ProceduralSkySun light, XMFLOAT4 const& rotation, float yaw_degrees) {
    XMFLOAT3 direction{};
    XMStoreFloat3(&direction,
                  XMVector3Rotate(XMVectorSet(light.direction[0], light.direction[1], light.direction[2], 0), XMLoadFloat4(&rotation)));
    float const angle = XMConvertToRadians(yaw_degrees);
    float const cosine = std::cos(angle), sine = std::sin(angle);
    light.direction = {cosine * direction.x - sine * direction.z, direction.y, sine * direction.x + cosine * direction.z};
    return light;
}

void publish_clock_sky(EvaluatedEnvironment& environment, EntityId entity, XMFLOAT4 const& orientation, SkyClock const& clock,
                       SkyBakeQueue* queue) {
    auto const celestial = evaluate_sky_clock(clock);
    auto       moon = celestial.moon;
    // A below-horizon Moon supplies no useful diffuse illumination in this approximation.
    moon.illuminance = celestial.moon_direct_illuminance;
    SkyBakeRequest request{.texture = environment.texture,
                           .environment_entity = entity,
                           .world_to_environment = environment.world_to_environment,
                           .yaw_degrees = environment.yaw_degrees,
                           .parameters = *environment.sky,
                           .sun = environment_light(celestial.sun, orientation, environment.yaw_degrees),
                           .state = {.moon = environment_light(moon, orientation, environment.yaw_degrees),
                                     .elapsed_hours = celestial.elapsed_hours,
                                     .night = assets::procedural_night_weight(celestial.sun.direction[1])},
                           .celestial = celestial};
    auto product = queue
                       ? queue->resolve(std::move(request))
                       : SkyBakePublication{celestial, assets::procedural_sky_environment(request.parameters, request.sun, request.state)};
    if (queue) {
        environment.world_to_environment = product.world_to_environment;
        environment.yaw_degrees = product.yaw_degrees;
    }
    environment.encoded = std::move(product.encoded);
    environment.celestial = product.celestial;
    environment.sky_sun = product.celestial.sun;
}

std::shared_ptr<std::vector<std::uint8_t> const> solid_environment(std::array<float, 3> color) {
    using Image = std::vector<std::uint8_t> const;
    static std::mutex                                                         mutex;
    static std::vector<std::pair<std::array<float, 3>, std::weak_ptr<Image>>> cache;
    std::lock_guard                                                           lock(mutex);
    std::erase_if(cache, [](auto const& entry) { return entry.second.expired(); });
    for (auto const& [cached_color, pixels] : cache) {
        if (cached_color == color) {
            if (auto existing = pixels.lock()) {
                return existing;
            }
        }
    }
    auto encoded = std::make_shared<Image>(
        platform::encode_radiance_hdr({2U, 1U, {color[0], color[1], color[2], 1.F, color[0], color[1], color[2], 1.F}}));
    cache.emplace_back(color, encoded);
    return encoded;
}

void extract_environment(RenderWorldSnapshot& world, EntityWorld const& document, EntityTransforms const& transforms,
                         Environment const& active_environment, EntityId active_entity, assets::AssetDatabase const& database,
                         EvaluatedLight const* atmosphere_sun, SkyClock const* clock = nullptr, SkyBakeQueue* sky_bake = nullptr) {
    auto&      environment = world.environment;
    bool const visible = active_entity == 0U || entity_visible(document, active_entity);
    auto const source = active_environment.sky_source();
    bool const emitting = visible && (active_entity == 0U || (source != EnvironmentSource::None &&
                                                              (source != EnvironmentSource::Texture || active_environment.texture)));
    environment = {.strength = emitting ? active_environment.strength : 0,
                   .yaw_degrees = active_environment.yaw_degrees,
                   .texture = active_environment.texture,
                   .encoded = {}};
    auto rotation = XMMatrixRotationRollPitchYaw(XMConvertToRadians(active_environment.pitch_degrees), 0,
                                                 XMConvertToRadians(active_environment.roll_degrees));
    if (active_entity != 0U) {
        rotation *= direction_orientation(transforms.world(*transforms.index(active_entity)));
    }
    XMFLOAT4 orientation{};
    XMStoreFloat4(&orientation, XMQuaternionConjugate(XMQuaternionRotationMatrix(rotation)));
    environment.world_to_environment = {orientation.x, orientation.y, orientation.z, orientation.w};
    if (visible) {
        environment.atmosphere.fog_density_per_m = active_environment.fog_density_per_m;
        environment.atmosphere.fog_base_height_m = active_environment.fog_base_height_m;
        environment.atmosphere.fog_height_falloff_m = active_environment.fog_height_falloff_m;
        environment.atmosphere.fog_range_m = active_environment.fog_range_m;
    }
    auto const* record = environment.texture ? database.find(environment.texture) : nullptr;
    auto const* texture = record ? record->get<assets::EnvironmentTextureAsset>() : nullptr;
    if (environment.texture && !texture) {
        throw std::invalid_argument("An environment needs an Environment Texture asset.");
    }
    auto const* sky = source == EnvironmentSource::ProceduralAtmosphere ? &active_environment.procedural_sky
                      : texture && texture->sky                         ? &*texture->sky
                                                                        : nullptr;
    if (visible && sky) {
        environment.sky = *sky;
        environment.atmosphere.aerial_strength = active_environment.aerial_strength;
        environment.atmosphere.rayleigh_density = sky->rayleigh_density;
        environment.atmosphere.mie_density = sky->mie_density;
        environment.atmosphere.observer_altitude_m = sky->observer_altitude_m;
    }
    if (clock && environment.sky) {
        publish_clock_sky(environment, active_entity, orientation, *clock, sky_bake);
        return;
    }
    if (sky_bake) {
        sky_bake->reset();
    }
    if (visible && source == EnvironmentSource::SolidColor) {
        environment.encoded = solid_environment(active_environment.solid_color);
        return;
    }
    if (!sky && texture) {
        environment.encoded = {record->payload_data(), &texture->encoded};
        environment.image_based = texture->image_based;
        return;
    }
    if (!sky || (!visible && !texture)) {
        return;
    }
    if (atmosphere_sun) {
        auto const& light = atmosphere_sun->properties;
        environment.sky_sun = {.direction = {light.direction.x, light.direction.y, light.direction.z},
                               .color = {light.color.x, light.color.y, light.color.z},
                               .illuminance = light.intensity};
    }
    // Use the same orientation and yaw as environment_uv to keep forward
    // scattering aligned with the direct source in world space.
    environment.encoded =
        assets::procedural_sky_environment(*sky, environment_light(environment.sky_sun, orientation, environment.yaw_degrees));
}
} // namespace

RenderWorldSnapshot extract_render_world(SceneDocument const& authored, assets::AssetDatabase const& database, AnimationSystem* animation,
                                         SkyBakeQueue* sky_bake, SkyClock const* playback_clock, CameraViewSelection view,
                                         std::chrono::nanoseconds particle_time, std::span<ClothPose const> cloth,
                                         ParticleExtraction particles) {
    TAJS_PROFILE_SCOPE_CATEGORY("Scene.Extract.Scene", tajs::diagnostics::Category::Scene);
    std::optional<SceneDocument> resolved;
    if (needs_scene_resolution(authored)) {
        resolved = instantiate_scene(authored, database);
    }
    AnimationSystem local_animation;
    if ((resolved ? *resolved : authored).registry().count<AnimationPlayerComponent>() != 0U) {
        if (!resolved) {
            resolved = authored;
        }
        if (!animation) {
            animation = &local_animation;
        }
        animation->evaluate(*resolved, database);
    } else if (animation) {
        animation->reset();
        animation = nullptr;
    }
    if (has_terrain_anchors(resolved ? *resolved : authored)) {
        if (!resolved) {
            resolved = authored;
        }
        evaluate_terrain_anchors(*resolved, database);
    }
    auto const& document = resolved ? *resolved : authored;
    auto const  transforms = validate_scene(document, animation ? TransformValidation::FiniteAffine : TransformValidation::Invertible);
    RenderWorldSnapshot world;
    world.camera_entity = view.entity ? *view.entity : select_runtime_camera(document);
    if (world.camera_entity) {
        world.camera = evaluate_entity_camera(document, world.camera_entity, transforms, view.clipping);
    }
    extract_graph(world, document, transforms, database, animation, particle_time, cloth, particles);
    extract_foliage(world, document, transforms, database);
    if (!world.sections.empty() && world.particle_batch)
        materialize_particles(world);
    auto const  atmosphere_sun = std::ranges::find(world.lights, document.active_sun, &EvaluatedLight::entity);
    auto const& environment = scene_environment(document);
    auto const* clock = environment.sky_clock ? (playback_clock ? playback_clock : &*environment.sky_clock) : nullptr;
    extract_environment(world, document, transforms, environment, document.active_environment, database,
                        atmosphere_sun == world.lights.end() ? nullptr : &*atmosphere_sun, clock, sky_bake);
    if (world.environment.celestial) {
        apply_celestial_lights(world, document.active_sun);
    }
    if (auto cells = index_world_cells(document, database); !cells.cells.empty()) {
        materialize_particles(world);
        auto proxies = index_terrain_proxies(cells, world.sections);
        world.cell_source =
            std::make_shared<RenderCellSource const>(RenderCellSource{std::move(cells), world.sections, world.lights, std::move(proxies)});
        stream_render_cells(world, world.camera.position);
    }
    return world;
}

RenderWorldSnapshot extract_render_world(EntityWorld const& authored, assets::AssetDatabase const& database, AnimationSystem* animation) {
    TAJS_PROFILE_SCOPE_CATEGORY("Scene.Extract.Graph", tajs::diagnostics::Category::Scene);
    std::optional<EntityWorld> resolved;
    if (needs_scene_resolution(authored)) {
        resolved = resolve_scene_instances(authored, database).graph;
    }
    AnimationSystem local_animation;
    if ((resolved ? *resolved : authored).registry().count<AnimationPlayerComponent>() != 0U) {
        if (!resolved) {
            resolved = authored;
        }
        if (!animation) {
            animation = &local_animation;
        }
        animation->evaluate(*resolved, database);
    } else if (animation) {
        animation->reset();
        animation = nullptr;
    }
    if (has_terrain_anchors(resolved ? *resolved : authored)) {
        if (!resolved) {
            resolved = authored;
        }
        evaluate_terrain_anchors(*resolved, database);
    }
    auto const&         graph = resolved ? *resolved : authored;
    auto const          transforms = validate_graph(graph, animation ? TransformValidation::FiniteAffine : TransformValidation::Invertible);
    RenderWorldSnapshot world;
    extract_graph(world, graph, transforms, database, animation);
    auto const atmosphere_sun = std::ranges::find_if(world.lights, [](EvaluatedLight const& light) {
        return light.entity < first_inherited_entity_id && light.kind == LightKind::Directional;
    });
    for (auto const entity : graph.entities()) {
        if (auto const* environment = graph.try_get<Environment>(entity); entity < first_inherited_entity_id && environment) {
            auto const* clock = environment->sky_source() == EnvironmentSource::ProceduralAtmosphere && environment->sky_clock
                                    ? &*environment->sky_clock
                                    : nullptr;
            extract_environment(world, graph, transforms, *environment, entity, database,
                                atmosphere_sun == world.lights.end() ? nullptr : &*atmosphere_sun, clock);
            if (world.environment.celestial) {
                apply_celestial_lights(world, atmosphere_sun == world.lights.end() ? 0 : atmosphere_sun->entity);
            }
            break;
        }
    }
    return world;
}

Bounds evaluated_bounds(RenderWorldSnapshot const& world, EntityId const entity, XMFLOAT3 position) {
    constexpr auto radius = local_light_marker_radius;
    Bounds         bounds{.min = {position.x - radius, position.y - radius, position.z - radius},
                          .max = {position.x + radius, position.y + radius, position.z + radius}};
    bool           seen = false;
    for (auto const& section : world.sections) {
        if (section.id != entity) {
            continue;
        }
        if (!seen) {
            bounds = section.bounds;
            seen = true;
        } else {
            XMStoreFloat3(&bounds.min, XMVectorMin(XMLoadFloat3(&bounds.min), XMLoadFloat3(&section.bounds.min)));
            XMStoreFloat3(&bounds.max, XMVectorMax(XMLoadFloat3(&bounds.max), XMLoadFloat3(&section.bounds.max)));
        }
    }
    return bounds;
}
} // namespace tajs::scene
