#include "editor/scene_tools.h"

#include "engine/platform/image.h"

#include <DirectXCollision.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <ranges>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace tajs::editor {
namespace {
using namespace DirectX;

struct Ray {
    XMFLOAT3 origin;
    XMFLOAT3 direction;
    float    limit;
};

Ray viewport_ray(scene::Camera const& camera, float const x, float const y, float const width, float const height) {
    auto const  inverse = XMMatrixInverse(nullptr, camera.view() * camera.projection(width / height));
    float const screen_x = ((x + 0.5F) / width) * 2.0F - 1.0F;
    float const screen_y = 1.0F - ((y + 0.5F) / height) * 2.0F;
    auto const  near_point = XMVector3TransformCoord(XMVectorSet(screen_x, screen_y, 0, 1), inverse);
    auto const  middle = XMVector3TransformCoord(XMVectorSet(screen_x, screen_y, 0.5F, 1), inverse);
    auto const  direction = XMVector3Normalize(middle - near_point);
    float const clip_scale = 1.0F / XMVectorGetX(XMVector3Dot(direction, camera.forward()));
    Ray         ray{};
    XMStoreFloat3(&ray.origin, near_point);
    XMStoreFloat3(&ray.direction, direction);
    ray.limit =
        camera.far_distance_m == 0.0F ? std::numeric_limits<float>::max() : (camera.far_distance_m - camera.near_distance_m) * clip_scale;
    return ray;
}

class PickCoverage {
public:
    bool covered(assets::SurfaceMaterial const& material, XMFLOAT2 const uv, float const vertex_alpha) {
        if (!material.alpha_blend && material.alpha_cutoff <= 0.0F) {
            return true;
        }
        auto        opacity = std::clamp(material.opacity * vertex_alpha, 0.0F, 1.0F);
        auto const& binding = material.base_color_texture;
        if (opacity > 0.0F && binding.image) {
            auto found = images_.find(binding.image.get());
            if (found == images_.end()) {
                found = images_.emplace(binding.image.get(), platform::decode_texture_image(binding.image->bytes())).first;
            }
            opacity *= sample_alpha(found->second, binding, uv);
        }
        return opacity >= material.alpha_cutoff && (!material.alpha_blend || opacity > 0.0F);
    }

private:
    static float normalized(float value, assets::TextureAddress const address) {
        if (!std::isfinite(value)) {
            return 0.0F;
        }
        if (address == assets::TextureAddress::Repeat) {
            return value - std::floor(value);
        }
        if (address == assets::TextureAddress::Mirror) {
            value = std::fmod(std::abs(value), 2.0F);
            return value <= 1.0F ? value : 2.0F - value;
        }
        return std::clamp(value, 0.0F, 1.0F);
    }

    static unsigned texel(int const coordinate, unsigned const size, assets::TextureAddress const address) {
        auto const extent = static_cast<int>(size);
        if (address == assets::TextureAddress::Repeat) {
            return static_cast<unsigned>((coordinate % extent + extent) % extent);
        }
        return static_cast<unsigned>(std::clamp(coordinate, 0, extent - 1));
    }

    static float sample_alpha(platform::RgbaImage const& image, assets::TextureBinding const& binding, XMFLOAT2 const uv) {
        // The camera and ray shaders use bilinear level-zero coverage. Alpha is
        // linear for both color/data views, so picking needs no color conversion.
        float const cosine = std::cos(binding.transform.rotation);
        float const sine = std::sin(binding.transform.rotation);
        float const u = uv.x * binding.transform.scale[0];
        float const v = uv.y * binding.transform.scale[1];
        float const transformed_u = cosine * u - sine * v + binding.transform.offset[0];
        float const transformed_v = sine * u + cosine * v + binding.transform.offset[1];
        float const x = normalized(transformed_u, binding.address_u) * static_cast<float>(image.width) - 0.5F;
        float const y = normalized(transformed_v, binding.address_v) * static_cast<float>(image.height) - 0.5F;
        auto const  left = static_cast<int>(std::floor(x));
        auto const  top = static_cast<int>(std::floor(y));
        auto const  at = [&](int const column, int const row) {
            auto const offset = (static_cast<std::size_t>(texel(row, image.height, binding.address_v)) * image.width +
                                 texel(column, image.width, binding.address_u)) *
                                4U;
            return static_cast<float>(image.pixels[offset + 3U]) / 255.0F;
        };
        return std::lerp(std::lerp(at(left, top), at(left + 1, top), x - static_cast<float>(left)),
                         std::lerp(at(left, top + 1), at(left + 1, top + 1), x - static_cast<float>(left)), y - static_cast<float>(top));
    }

    std::unordered_map<assets::ImageAsset const*, platform::RgbaImage> images_;
};

float mesh_hit(Ray const& ray, assets::MeshAsset const& mesh, assets::SurfaceMaterial const& material, PickCoverage& coverage) {
    auto const  origin = XMLoadFloat3(&ray.origin);
    auto const  direction = XMLoadFloat3(&ray.direction);
    auto const  min = XMLoadFloat3(&mesh.min);
    auto const  max = XMLoadFloat3(&mesh.max);
    BoundingBox box;
    XMStoreFloat3(&box.Center, (min + max) * 0.5F);
    XMStoreFloat3(&box.Extents, (max - min) * 0.5F);
    float distance = 0.0F;
    if (!box.Intersects(origin, direction, distance)) {
        return std::numeric_limits<float>::infinity();
    }

    float nearest = std::numeric_limits<float>::infinity();
    for (std::size_t triangle = 0ULL; triangle + 2ULL < mesh.indices.size(); triangle += 3ULL) {
        auto const& va = mesh.vertices[mesh.indices[triangle]];
        auto const& vb = mesh.vertices[mesh.indices[triangle + 1ULL]];
        auto const& vc = mesh.vertices[mesh.indices[triangle + 2ULL]];
        auto const  a = XMLoadFloat3(&va.position);
        auto const  b = XMLoadFloat3(&vb.position);
        auto const  c = XMLoadFloat3(&vc.position);
        if (TriangleTests::Intersects(origin, direction, a, b, c, distance) && distance < nearest && distance < ray.limit) {
            XMFLOAT2 uv{};
            float    vertex_alpha = 1.0F;
            if (material.alpha_blend || material.alpha_cutoff > 0.0F) {
                auto const   ab = b - a;
                auto const   ac = c - a;
                auto const   ap = origin + direction * distance - a;
                double const aa = XMVectorGetX(XMVector3Dot(ab, ab));
                double const bb = XMVectorGetX(XMVector3Dot(ac, ac));
                double const cross = XMVectorGetX(XMVector3Dot(ab, ac));
                double const pa = XMVectorGetX(XMVector3Dot(ap, ab));
                double const pc = XMVectorGetX(XMVector3Dot(ap, ac));
                double const denominator = aa * bb - cross * cross;
                if (!(denominator > 0.0)) {
                    continue;
                }
                auto const  weight_b = static_cast<float>((bb * pa - cross * pc) / denominator);
                auto const  weight_c = static_cast<float>((aa * pc - cross * pa) / denominator);
                auto const& ua = material.base_color_texture.texcoord == 0 ? va.uv : va.uv1;
                auto const& ub = material.base_color_texture.texcoord == 0 ? vb.uv : vb.uv1;
                auto const& uc = material.base_color_texture.texcoord == 0 ? vc.uv : vc.uv1;
                uv = {ua.x + weight_b * (ub.x - ua.x) + weight_c * (uc.x - ua.x),
                      ua.y + weight_b * (ub.y - ua.y) + weight_c * (uc.y - ua.y)};
                vertex_alpha = va.color.w + weight_b * (vb.color.w - va.color.w) + weight_c * (vc.color.w - va.color.w);
            }
            if (coverage.covered(material, uv, vertex_alpha)) {
                nearest = distance;
            }
        }
    }
    return nearest;
}

float section_hit(Ray const& ray, scene::EvaluatedStaticMeshSection const& section, PickCoverage& coverage) {
    auto const inverse = XMMatrixInverse(nullptr, XMLoadFloat4x4(&section.transform));
    auto const direction = XMVector3TransformNormal(XMLoadFloat3(&ray.direction), inverse);
    auto const scale = XMVectorGetX(XMVector3Length(direction));
    if (!(scale > 0.0F) || !std::isfinite(scale)) {
        return std::numeric_limits<float>::infinity();
    }
    Ray local{};
    XMStoreFloat3(&local.origin, XMVector3TransformCoord(XMLoadFloat3(&ray.origin), inverse));
    XMStoreFloat3(&local.direction, direction / scale);
    local.limit = ray.limit * scale;
    return mesh_hit(local, *section.mesh, section.material, coverage) / scale;
}

float nontriangle_hit(Ray const& ray, scene::EvaluatedStaticMeshSection const& section, PickCoverage& coverage, FXMMATRIX view_projection,
                      float x, float y, float width, float height) {
    auto const&    mesh = *section.mesh;
    unsigned const stride = assets::vertices_per_primitive(mesh.topology);
    if (stride != 1U && stride != 2U)
        return std::numeric_limits<float>::infinity();
    auto const local_to_world = XMLoadFloat4x4(&section.transform);
    auto const local_to_clip = local_to_world * view_projection;
    auto const position = [&](std::uint32_t index) { return XMVectorSetW(XMLoadFloat3(&mesh.vertices[index].position), 1.F); };
    auto const clip = [&](std::uint32_t index) {
        XMFLOAT4 result{};
        XMStoreFloat4(&result, XMVector4Transform(position(index), local_to_clip));
        return result;
    };
    auto const interpolate = [](XMFLOAT4 a, XMFLOAT4 b, float t) {
        return XMFLOAT4{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t};
    };
    auto const planes = [](XMFLOAT4 p) { return std::array{p.w + p.x, p.w - p.x, p.w + p.y, p.w - p.y, p.z, p.w - p.z}; };
    auto const project = [&](XMFLOAT4 p) { return XMFLOAT2{(p.x / p.w + 1.F) * width * .5F, (1.F - p.y / p.w) * height * .5F}; };
    float      nearest = std::numeric_limits<float>::infinity();
    for (std::size_t index = 0; index + stride <= mesh.indices.size(); index += stride) {
        auto const a_index = mesh.indices[index], b_index = mesh.indices[index + stride - 1U];
        auto const a = clip(a_index), b = clip(b_index);
        auto const pa = planes(a), pb = planes(b);
        float      first = 0, last = 1;
        bool       outside = false;
        for (std::size_t plane = 0; plane < pa.size(); ++plane) {
            if (pa[plane] < 0 && pb[plane] < 0) {
                outside = true;
                break;
            }
            if ((pa[plane] < 0) != (pb[plane] < 0)) {
                float const t = pa[plane] / (pa[plane] - pb[plane]);
                if (pa[plane] < 0)
                    first = std::max(first, t);
                else
                    last = std::min(last, t);
            }
        }
        if (outside || first > last)
            continue;
        auto const start = interpolate(a, b, first), end = interpolate(a, b, last);
        if (!(start.w > 0 && end.w > 0))
            continue;
        auto const  s = project(start), e = project(end);
        float const dx = e.x - s.x, dy = e.y - s.y, length_squared = dx * dx + dy * dy;
        float const t = length_squared > 0 ? std::clamp(((x + .5F - s.x) * dx + (y + .5F - s.y) * dy) / length_squared, 0.F, 1.F) : 0.F;
        float const error_x = s.x + t * dx - (x + .5F), error_y = s.y + t * dy - (y + .5F);
        if (stride == 1U ? (std::abs(error_x) > .5F || std::abs(error_y) > .5F) : error_x * error_x + error_y * error_y > .25F)
            continue;
        // Attributes and world position use perspective-correct interpolation,
        // including lines clipped by the near/far planes.
        float const wa = (1 - t) / start.w, wb = t / end.w;
        float const weight = (first * wa + last * wb) / (wa + wb);
        auto const  world = XMVector4Transform(XMVectorLerp(position(a_index), position(b_index), weight), local_to_world);
        float const distance = XMVectorGetX(XMVector3Dot(world - XMLoadFloat3(&ray.origin), XMLoadFloat3(&ray.direction)));
        if (distance < 0 || distance >= nearest || distance >= ray.limit)
            continue;
        auto const&    va = mesh.vertices[a_index];
        auto const&    vb = mesh.vertices[b_index];
        auto const&    ua = section.material.base_color_texture.texcoord == 0 ? va.uv : va.uv1;
        auto const&    ub = section.material.base_color_texture.texcoord == 0 ? vb.uv : vb.uv1;
        XMFLOAT2 const uv{ua.x + (ub.x - ua.x) * weight, ua.y + (ub.y - ua.y) * weight};
        if (coverage.covered(section.material, uv, va.color.w + (vb.color.w - va.color.w) * weight))
            nearest = distance;
    }
    return nearest;
}
} // namespace

std::vector<OutlinerEntry> scene_outliner(scene::EntityWorld const& document) {
    std::unordered_map<scene::EntityId, std::vector<std::size_t>> children;
    for (std::size_t index = 0ULL; index < document.size(); ++index) {
        auto const id = document.entities()[index];
        children[document.get<scene::ParentComponent>(id).entity].push_back(index);
    }
    std::vector<OutlinerEntry> ordered, pending;
    ordered.reserve(document.size());
    auto const push_children = [&](scene::EntityId parent, unsigned const depth) {
        if (auto const found = children.find(parent); found != children.end()) {
            for (auto const item : found->second | std::views::reverse) {
                pending.push_back({.object = item, .depth = depth});
            }
        }
    };
    push_children(0ULL, 0U);
    while (!pending.empty()) {
        auto const entry = pending.back();
        pending.pop_back();
        ordered.push_back(entry);
        if (auto const id = document.entities()[entry.object]) {
            push_children(id, entry.depth + 1U);
        }
    }
    return ordered;
}

std::vector<std::uint8_t> hidden_graph_entities(scene::EntityWorld const& graph, std::unordered_set<scene::EntityId> const& hidden) {
    if (hidden.empty()) {
        return {};
    }
    std::vector<std::uint8_t> result(graph.size());
    std::vector<std::uint8_t> ancestry;
    for (auto const& entry : scene_outliner(graph)) {
        ancestry.resize(entry.depth);
        bool const inherited = !ancestry.empty() && ancestry.back() != 0;
        bool const invisible = inherited || hidden.contains(graph.entities()[entry.object]);
        auto const flag = invisible ? std::uint8_t{1} : std::uint8_t{0};
        result[entry.object] = flag;
        ancestry.push_back(flag);
    }
    return result;
}

namespace {
std::unordered_set<scene::EntityId> camera_transform_chain(scene::SceneDocument const& authored, scene::EntityId camera) {
    std::unordered_set<scene::EntityId> chain;
    if (!authored.has<scene::CameraComponent>(camera)) {
        return chain;
    }
    for (auto entity = camera; entity;) {
        chain.insert(entity);
        auto const* parent = authored.try_get<scene::ParentComponent>(entity);
        entity = parent ? parent->entity : 0U;
    }
    return chain;
}

void hide_viewport_entity(scene::SceneDocument& preview, scene::EntityId id, bool retain_camera_transform) {
    if (id == preview.active_camera) {
        preview.active_camera = 0;
    }
    if (id == preview.active_environment) {
        preview.active_environment = 0;
    }
    if (retain_camera_transform) {
        // A hidden camera still needs its authored pose and complete parent transform.
        preview.set<scene::VisibilityComponent>(id, {false});
        return;
    }
    // The visibility mask includes descendants, so no remaining entity loses its parent.
    static_cast<void>(preview.erase(id));
}
} // namespace

ViewportScene viewport_scene(scene::SceneDocument const& authored, std::unordered_set<scene::EntityId> const& hidden,
                             scene::EntityId preview_camera) {
    ViewportScene result{.preview = {}, .hidden = hidden_graph_entities(authored, hidden)};
    if (std::ranges::none_of(result.hidden, [](auto const flag) { return flag != 0; })) {
        return result;
    }
    auto&      preview = result.preview.emplace(authored);
    auto const camera_ancestors = camera_transform_chain(authored, preview_camera);
    for (std::size_t remaining = authored.size(); remaining != 0; --remaining) {
        auto const index = remaining - 1;
        if (!result.is_hidden(index)) {
            continue;
        }
        auto const id = authored.entities()[index];
        hide_viewport_entity(preview, id, camera_ancestors.contains(id));
    }
    return result;
}

namespace {
scene::EntityId pick_surfaces(scene::RenderWorldSnapshot const& world, scene::Camera const& camera, float const x, float const y,
                              float const width, float const height, std::optional<unsigned>* primitive, XMFLOAT3* position,
                              std::span<scene::EvaluatedStaticMeshSection const> edit_surfaces, bool select_foliage,
                              std::unordered_set<scene::EntityId> const* targets, bool markers = true) {
    if (primitive) {
        primitive->reset();
    }
    if (width <= 0.0F || height <= 0.0F) {
        return 0ULL;
    }
    auto const      ray = viewport_ray(camera, x, y, width, height);
    auto const      view_projection = camera.view() * camera.projection(width / height);
    scene::EntityId selected = 0ULL;
    float           nearest = ray.limit;
    PickCoverage    coverage;
    auto const      consider = [&](scene::EntityId entity, float const distance, std::optional<unsigned> section) {
        if (distance < nearest) {
            nearest = distance;
            selected = entity;
            if (primitive) {
                *primitive = section;
            }
        }
    };
    for (auto const& edit_surface : edit_surfaces) {
        consider(edit_surface.id, section_hit(ray, edit_surface, coverage), std::nullopt);
    }
    for (auto const& section : world.sections) {
        if ((!select_foliage && section.foliage_owner) ||
            std::ranges::contains(edit_surfaces, section.id, &scene::EvaluatedStaticMeshSection::id)) {
            continue;
        }
        consider(section.foliage_owner ? section.foliage_owner : section.id,
                 section.mesh->topology == assets::MeshTopology::Triangles
                     ? section_hit(ray, section, coverage)
                     : nontriangle_hit(ray, section, coverage, view_projection, x, y, width, height),
                 section.foliage_owner || section.static_mesh_lod != 0 ? std::nullopt : std::optional{section.primitive});
    }
    for (auto const& light : world.lights) {
        if (!markers || targets || light.entity == 0U) {
            continue;
        }
        BoundingSphere const marker{light.position, scene::local_light_marker_radius};
        float                distance = 0.0F;
        if (marker.Intersects(XMLoadFloat3(&ray.origin), XMLoadFloat3(&ray.direction), distance)) {
            consider(light.entity, std::max(distance, 0.0F), std::nullopt);
        }
    }
    if (targets && !targets->contains(selected)) {
        return 0;
    }
    if (selected && position) {
        XMStoreFloat3(position, XMLoadFloat3(&ray.origin) + nearest * XMLoadFloat3(&ray.direction));
    }
    return selected;
}
} // namespace

void orbit_camera(scene::Camera& camera, XMFLOAT3 pivot, float yaw, float pitch) {
    // Preserve the pivot's view-space coordinates even for off-centre picks.
    auto const center = XMLoadFloat3(&pivot);
    auto const offset = XMVector3TransformNormal(XMLoadFloat3(&camera.position) - center, camera.view());
    camera.turn(yaw, pitch);
    XMStoreFloat3(&camera.position, center + XMVector3TransformNormal(offset, XMMatrixTranspose(camera.view())));
}

float scroll_camera(scene::Camera& camera, float speed, float vertical, float horizontal, bool adjust_speed) {
    auto const steps = vertical + horizontal;
    if (adjust_speed)
        return std::clamp(speed * std::exp2(steps * .25F), .001F, 10000.F);
    camera.move(speed * .125F * steps, 0, 0);
    return speed;
}

scene::EntityId pick_object(scene::RenderWorldSnapshot const& world, scene::Camera const& camera, float x, float y, float width,
                            float height, std::optional<unsigned>* primitive, XMFLOAT3* position,
                            scene::EvaluatedStaticMeshSection const* edit_surface, bool select_foliage) {
    return pick_surfaces(world, camera, x, y, width, height, primitive, position, {edit_surface, edit_surface ? 1U : 0U}, select_foliage,
                         nullptr);
}

scene::EntityId pick_terrain(scene::RenderWorldSnapshot const& world, scene::Camera const& camera, XMFLOAT2 pixel, XMFLOAT2 viewport,
                             std::unordered_set<scene::EntityId> const&         targets,
                             std::span<scene::EvaluatedStaticMeshSection const> edit_surfaces, XMFLOAT3& position) {
    return pick_surfaces(world, camera, pixel.x, pixel.y, viewport.x, viewport.y, nullptr, &position, edit_surfaces, false, &targets);
}

XMFLOAT3 placement_target(scene::RenderWorldSnapshot const& world, scene::Camera const& camera, XMFLOAT2 pixel, XMFLOAT2 viewport,
                          float distance, bool& surface) {
    XMFLOAT3 result{};
    surface = pick_surfaces(world, camera, pixel.x, pixel.y, viewport.x, viewport.y, nullptr, &result, {}, true, nullptr, false) != 0;
    if (!surface) {
        XMFLOAT3 normal{};
        XMStoreFloat3(&normal, camera.forward());
        XMStoreFloat3(&result, XMLoadFloat3(&camera.position) + distance * camera.forward());
        result = viewport_plane_point(camera, pixel, viewport, result, normal).value_or(result);
    }
    return result;
}

XMFLOAT3 placement_translation(scene::Bounds const& bounds, XMFLOAT3 target, bool surface) {
    auto const center = .5F * (XMLoadFloat3(&bounds.min) + XMLoadFloat3(&bounds.max));
    auto const anchor = surface ? XMVectorSetY(center, bounds.min.y) : center;
    XMFLOAT3   result{};
    XMStoreFloat3(&result, XMLoadFloat3(&target) - anchor);
    return result;
}

scene::Bounds entity_bounds(scene::RenderWorldSnapshot const& world, scene::EntityWorld const& document,
                            scene::EntityTransforms const& transforms, std::size_t entity) {
    auto const                                                        root = document.entities()[entity];
    std::unordered_map<scene::EntityId, std::vector<scene::EntityId>> children;
    document.each<scene::ParentComponent>(
        [&](scene::EntityId id, scene::ParentComponent const& parent) { children[parent.entity].push_back(id); });
    std::vector subtree{root};
    for (std::size_t i = 0ULL; i < subtree.size(); ++i) {
        if (auto const found = children.find(subtree[i]); found != children.end()) {
            subtree.insert(subtree.end(), found->second.begin(), found->second.end());
        }
    }
    std::unordered_set<scene::EntityId> const members(subtree.begin(), subtree.end());
    std::optional<scene::Bounds>              result;
    auto const                                include = [&](scene::Bounds const& bounds) {
        if (!result) {
            result = bounds;
        } else {
            XMStoreFloat3(&result->min, XMVectorMin(XMLoadFloat3(&result->min), XMLoadFloat3(&bounds.min)));
            XMStoreFloat3(&result->max, XMVectorMax(XMLoadFloat3(&result->max), XMLoadFloat3(&bounds.max)));
        }
    };
    for (auto const& section : world.sections) {
        if (members.contains(section.id)) {
            include(section.bounds);
        }
    }
    auto const marker = [&](std::size_t i) {
        auto const    position = transforms.position(i);
        auto const    extent = XMVectorReplicate(scene::local_light_marker_radius);
        scene::Bounds point{};
        XMStoreFloat3(&point.min, XMLoadFloat3(&position) - extent);
        XMStoreFloat3(&point.max, XMLoadFloat3(&position) + extent);
        return point;
    };
    for (auto const child : subtree) {
        auto const index = *transforms.index(child);
        if (document.try_get<scene::CameraComponent>(child) || document.try_get<scene::LightComponent>(child) ||
            document.try_get<scene::ColliderComponent>(child)) {
            include(marker(index));
        }
    }
    return result.value_or(marker(entity));
}

std::optional<XMFLOAT3> viewport_plane_point(scene::Camera const& camera, XMFLOAT2 pixel, XMFLOAT2 viewport, XMFLOAT3 point,
                                             XMFLOAT3 normal) {
    if (viewport.x <= 0.0F || viewport.y <= 0.0F) {
        return std::nullopt;
    }
    Ray const  ray = viewport_ray(camera, pixel.x, pixel.y, viewport.x, viewport.y);
    auto const direction = XMLoadFloat3(&ray.direction);
    auto const origin = XMLoadFloat3(&ray.origin);
    auto const plane_normal = XMLoadFloat3(&normal);
    auto const denominator = XMVectorGetX(XMVector3Dot(direction, plane_normal));
    if (std::abs(denominator) < 1e-5F) {
        return std::nullopt;
    }
    float const distance = XMVectorGetX(XMVector3Dot(XMLoadFloat3(&point) - origin, plane_normal)) / denominator;
    if (!(distance > 0.0F && distance < ray.limit)) {
        return std::nullopt;
    }
    XMFLOAT3 result{};
    XMStoreFloat3(&result, origin + direction * distance);
    return result;
}

std::wstring wide(std::string_view const text) {
    if (text.empty()) {
        return {};
    }
    if (!std::in_range<int>(text.size())) {
        throw std::length_error("UTF-8 input is too long for Windows text conversion.");
    }
    auto const length = static_cast<int>(text.size());
    auto const count = MultiByteToWideChar(CP_UTF8, 0UL, text.data(), length, nullptr, 0);
    if (count == 0) {
        throw std::runtime_error("Could not measure UTF-8 text.");
    }
    std::wstring converted(static_cast<std::size_t>(count), L'\0');
    if (MultiByteToWideChar(CP_UTF8, 0UL, text.data(), length, converted.data(), count) != count) {
        throw std::runtime_error("Could not convert UTF-8 text.");
    }
    return converted;
}

std::string utf8(std::wstring_view const text) {
    if (text.empty()) {
        return {};
    }
    if (!std::in_range<int>(text.size())) {
        throw std::length_error("Wide text is too long for Windows text conversion.");
    }
    auto const length = static_cast<int>(text.size());
    auto const count = WideCharToMultiByte(CP_UTF8, 0UL, text.data(), length, nullptr, 0, nullptr, nullptr);
    if (count == 0) {
        throw std::runtime_error("Could not measure wide text.");
    }
    std::string converted(static_cast<std::size_t>(count), '\0');
    if (WideCharToMultiByte(CP_UTF8, 0UL, text.data(), length, converted.data(), count, nullptr, nullptr) != count) {
        throw std::runtime_error("Could not encode editor text as UTF-8.");
    }
    return converted;
}
} // namespace tajs::editor
