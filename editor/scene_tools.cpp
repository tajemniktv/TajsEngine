#include "editor/scene_tools.h"

#include "engine/platform/image.h"

#include <DirectXCollision.h>
#include <windows.h>

#include <algorithm>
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
    auto const  projection = camera.projection(width / height);
    float const screen_x = ((x + 0.5F) / width) * 2.0F - 1.0F;
    float const screen_y = 1.0F - ((y + 0.5F) / height) * 2.0F;
    auto const  forward = camera.forward();
    auto const  right = XMVector3Normalize(XMVector3Cross(XMVectorSet(0.0F, 1.0F, 0.0F, 0.0F), forward));
    auto const  up = XMVector3Cross(forward, right);
    auto const  direction =
        XMVector3Normalize(forward + right * (screen_x / XMVectorGetX(projection.r[0])) + up * (screen_y / XMVectorGetY(projection.r[1])));
    float const clip_scale = 1.0F / XMVectorGetX(XMVector3Dot(direction, forward));
    Ray         ray{};
    XMStoreFloat3(&ray.origin, XMLoadFloat3(&camera.position) + direction * (camera.near_distance_m * clip_scale));
    XMStoreFloat3(&ray.direction, direction);
    ray.limit = (camera.far_distance_m - camera.near_distance_m) * clip_scale;
    return ray;
}

class PickCoverage {
public:
    bool covered(assets::SurfaceMaterial const& material, XMFLOAT2 const uv) {
        if (!material.alpha_blend && material.alpha_cutoff <= 0.0F) {
            return true;
        }
        auto        opacity = std::clamp(material.opacity, 0.0F, 1.0F);
        auto const& binding = material.base_color_texture;
        if (opacity > 0.0F && binding.image) {
            auto found = images_.find(binding.image.get());
            if (found == images_.end()) {
                found = images_.emplace(binding.image.get(), platform::decode_texture_image(binding.image->encoded)).first;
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
        float const x = normalized(uv.x, binding.address_u) * static_cast<float>(image.width) - 0.5F;
        float const y = normalized(uv.y, binding.address_v) * static_cast<float>(image.height) - 0.5F;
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
            if ((material.alpha_blend || material.alpha_cutoff > 0.0F) && material.base_color_texture.image) {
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
            }
            if (coverage.covered(material, uv)) {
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

ViewportScene viewport_scene(scene::LevelDocument const& authored, std::unordered_set<scene::EntityId> const& hidden) {
    ViewportScene result{.preview = {}, .hidden = hidden_graph_entities(authored, hidden)};
    if (std::ranges::none_of(result.hidden, [](auto const flag) { return flag != 0; })) {
        return result;
    }
    auto& preview = result.preview.emplace(authored);
    for (std::size_t remaining = authored.size(); remaining != 0; --remaining) {
        auto const index = remaining - 1;
        if (result.is_hidden(index)) {
            auto const id = authored.entities()[index];
            if (id == preview.active_camera) {
                preview.active_camera = 0;
            }
            if (id == preview.active_environment) {
                preview.active_environment = 0;
            }
            if (id == preview.active_sun) {
                preview.active_sun = 0;
            }
            // The visibility mask includes descendants, so no remaining entity loses its parent.
            static_cast<void>(preview.erase(id));
        }
    }
    return result;
}

scene::EntityId pick_object(scene::RenderWorldSnapshot const& world, scene::Camera const& camera, float const x, float const y,
                            float const width, float const height) {
    if (width <= 0.0F || height <= 0.0F) {
        return 0ULL;
    }
    auto const      ray = viewport_ray(camera, x, y, width, height);
    scene::EntityId selected = 0ULL;
    float           nearest = ray.limit;
    PickCoverage    coverage;
    auto const      consider = [&](scene::EntityId entity, float const distance) {
        if (distance < nearest) {
            nearest = distance;
            selected = entity;
        }
    };
    for (auto const& section : world.sections) {
        consider(section.id, section_hit(ray, section, coverage));
    }
    for (auto const& light : world.local_lights) {
        BoundingSphere const marker{light.position, scene::local_light_marker_radius};
        float                distance = 0.0F;
        if (marker.Intersects(XMLoadFloat3(&ray.origin), XMLoadFloat3(&ray.direction), distance)) {
            consider(light.entity, std::max(distance, 0.0F));
        }
    }
    return selected;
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
