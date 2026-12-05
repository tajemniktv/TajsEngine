#include "editor/scene_tools.h"

#include <DirectXCollision.h>
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <string_view>
#include <unordered_map>

namespace tajs::editor {
namespace {
using namespace DirectX;

struct Ray {
    XMFLOAT3 origin;
    XMFLOAT3 direction;
    float limit;
};

Ray viewport_ray(const scene::Camera &camera, float x, float y, float width, float height) {
    const auto projection = camera.projection(width / height);
    const float screen_x = ((x + 0.5f) / width) * 2 - 1;
    const float screen_y = 1 - ((y + 0.5f) / height) * 2;
    const auto forward = camera.forward();
    const auto right = XMVector3Normalize(XMVector3Cross(XMVectorSet(0, 1, 0, 0), forward));
    const auto up = XMVector3Cross(forward, right);
    const auto direction = XMVector3Normalize(forward + right * (screen_x / XMVectorGetX(projection.r[0])) +
                                              up * (screen_y / XMVectorGetY(projection.r[1])));
    const float clip_scale = 1 / XMVectorGetX(XMVector3Dot(direction, forward));
    Ray ray{};
    XMStoreFloat3(&ray.origin, XMLoadFloat3(&camera.position) + direction * (camera.near_distance_m * clip_scale));
    XMStoreFloat3(&ray.direction, direction);
    ray.limit = (camera.far_distance_m - camera.near_distance_m) * clip_scale;
    return ray;
}

float column_hit(const Ray &ray, const XMFLOAT3 &size) {
    const auto [x, y, z] = ray.direction;
    const auto [ox, oy, oz] = ray.origin;
    const float radius_squared = size.x * size.x;
    float nearest = std::numeric_limits<float>::infinity();
    const float length_squared = x * x + z * z;
    if (length_squared > 1e-8f) {
        const float half_b = ox * x + oz * z;
        const float discriminant = half_b * half_b - length_squared * (ox * ox + oz * oz - radius_squared);
        if (discriminant >= 0) {
            const float root = std::sqrt(discriminant);
            for (const float t : {(-half_b - root) / length_squared, (-half_b + root) / length_squared}) {
                const float elevation = oy + t * y;
                if (t >= 0 && elevation >= 0 && elevation <= size.y) {
                    nearest = std::min(nearest, t);
                }
            }
        }
    }
    if (std::abs(y) > 1e-6f) {
        for (const float plane : {0.0f, size.y}) {
            const float t = (plane - oy) / y;
            const float radial_x = ox + t * x;
            const float radial_z = oz + t * z;
            if (t >= 0 && radial_x * radial_x + radial_z * radial_z <= radius_squared) {
                nearest = std::min(nearest, t);
            }
        }
    }
    return nearest;
}

float box_hit(const Ray &ray, const XMFLOAT3 &size) {
    const BoundingBox box{{}, {size.x / 2, size.y / 2, size.z / 2}};
    float distance;
    if (box.Intersects(XMLoadFloat3(&ray.origin), XMLoadFloat3(&ray.direction), distance)) {
        return std::max(distance, 0.0f);
    }
    return std::numeric_limits<float>::infinity();
}

float mesh_hit(const Ray &ray, const assets::MeshAsset &mesh) {
    const auto origin = XMLoadFloat3(&ray.origin);
    const auto direction = XMLoadFloat3(&ray.direction);
    const auto min = XMLoadFloat3(&mesh.min);
    const auto max = XMLoadFloat3(&mesh.max);
    BoundingBox box;
    XMStoreFloat3(&box.Center, (min + max) * 0.5f);
    XMStoreFloat3(&box.Extents, (max - min) * 0.5f);
    float distance;
    if (!box.Intersects(origin, direction, distance)) {
        return std::numeric_limits<float>::infinity();
    }

    float nearest = std::numeric_limits<float>::infinity();
    for (std::size_t triangle = 0; triangle + 2 < mesh.indices.size(); triangle += 3) {
        const auto a = XMLoadFloat3(&mesh.vertices[mesh.indices[triangle]].position);
        const auto b = XMLoadFloat3(&mesh.vertices[mesh.indices[triangle + 1]].position);
        const auto c = XMLoadFloat3(&mesh.vertices[mesh.indices[triangle + 2]].position);
        if (TriangleTests::Intersects(origin, direction, a, b, c, distance)) {
            nearest = std::min(nearest, distance);
        }
    }
    return nearest;
}

float object_hit(const Ray &ray, const scene::SceneObject &object, const XMMATRIX &world) {
    float nearest = std::numeric_limits<float>::infinity();
    const bool local_light = object.components.light ? object.components.light->kind != scene::LightKind::Directional :
                              scene::is_local_light(object.shape);
    if (local_light) {
        XMFLOAT3 center;
        XMStoreFloat3(&center, world.r[3]);
        const BoundingSphere marker{center, scene::local_light_marker_radius};
        float distance;
        if (marker.Intersects(XMLoadFloat3(&ray.origin), XMLoadFloat3(&ray.direction), distance)) {
            nearest = std::max(distance, 0.0f);
        }
    }
    if (!scene::has_geometry(object.shape) || (object.components.mesh_renderer && !object.components.mesh_renderer->visible)) {
        return nearest;
    }
    const auto transform = object.shape == scene::Shape::Mesh ? scene::geometry_transform(object, world) : world;
    const auto inverse = XMMatrixInverse(nullptr, transform);
    const auto direction = XMVector3TransformNormal(XMLoadFloat3(&ray.direction), inverse);
    const auto scale = XMVectorGetX(XMVector3Length(direction));
    if (!(scale > 0) || !std::isfinite(scale)) {
        return nearest;
    }
    Ray local;
    XMStoreFloat3(&local.origin, XMVector3TransformCoord(XMLoadFloat3(&ray.origin), inverse));
    XMStoreFloat3(&local.direction, direction / scale);
    local.limit = ray.limit * scale;
    switch (object.shape) {
        case scene::Shape::Box: return std::min(nearest, box_hit(local, object.size) / scale);
        case scene::Shape::Column: return std::min(nearest, column_hit(local, object.size) / scale);
        case scene::Shape::Mesh:
            if (object.resolved_primitives) {
                for (const auto &primitive : *object.resolved_primitives) {
                    nearest = std::min(nearest, mesh_hit(local, *primitive.mesh) / scale);
                }
            } else if (object.mesh) {
                nearest = std::min(nearest, mesh_hit(local, *object.mesh) / scale);
            }
            break;
        case scene::Shape::PointLight:
        case scene::Shape::SpotLight:
        case scene::Shape::Group: break;
    }
    return nearest;
}

} // namespace

std::vector<OutlinerEntry> scene_outliner(const scene::SceneDocument &document) {
    std::unordered_map<scene::EntityId, std::vector<std::size_t>> children;
    for (std::size_t index = 0; index < document.objects.size(); ++index) {
        children[document.objects[index].parent].push_back(index);
    }
    std::vector<OutlinerEntry> ordered, pending;
    ordered.reserve(document.objects.size());
    const auto push_children = [&](scene::EntityId parent, unsigned depth) {
        if (const auto found = children.find(parent); found != children.end()) {
            for (auto item = found->second.rbegin(); item != found->second.rend(); ++item) {
                pending.push_back({*item, depth});
            }
        }
    };
    push_children(0, 0);
    while (!pending.empty()) {
        const auto entry = pending.back();
        pending.pop_back();
        ordered.push_back(entry);
        if (const auto id = document.objects[entry.object].id) {
            push_children(id, entry.depth + 1);
        }
    }
    return ordered;
}

ViewportScene viewport_scene(const scene::SceneDocument &authored, const std::unordered_set<scene::EntityId> &hidden,
                             bool sun_hidden) {
    ViewportScene result;
    result.sun_hidden = sun_hidden;
    std::size_t hidden_count = 0;
    if (!hidden.empty()) {
        result.hidden.resize(authored.objects.size());
        std::vector<std::uint8_t> ancestry;
        for (const auto &entry : scene_outliner(authored)) {
            ancestry.resize(entry.depth);
            const bool inherited = !ancestry.empty() && ancestry.back();
            const bool invisible = inherited || hidden.contains(authored.objects[entry.object].id);
            result.hidden[entry.object] = invisible;
            ancestry.push_back(invisible);
            hidden_count += invisible;
        }
    }
    if (hidden_count == 0 && !sun_hidden) {
        return result;
    }
    auto &preview = result.preview.emplace(authored);
    bool active_sun_hidden = false;
    std::size_t written = 0;
    for (std::size_t index = 0; index < preview.objects.size(); ++index) {
        if (!result.is_hidden(index)) {
            if (written != index) {
                preview.objects[written] = std::move(preview.objects[index]);
            }
            ++written;
        } else {
            const auto id = preview.objects[index].id;
            if (id == preview.active_camera) preview.active_camera = 0;
            if (id == preview.active_environment) preview.active_environment = 0;
            if (id == preview.active_sun) {
                preview.active_sun = 0;
                active_sun_hidden = true;
            }
        }
    }
    preview.objects.resize(written);
    if (sun_hidden && preview.active_sun) {
        const auto entity = std::ranges::find(preview.objects, preview.active_sun, &scene::SceneObject::id);
        if (entity != preview.objects.end() && entity->components.light) entity->components.light->properties.intensity = 0;
    } else if (sun_hidden || active_sun_hidden) {
        preview.directional_intensity = 0;
    }
    return result;
}

scene::EntityId pick_object(const scene::SceneDocument &document, const scene::Camera &camera,
                            float x, float y, float width, float height) {
    if (width <= 0 || height <= 0) {
        return 0;
    }
    const Ray ray = viewport_ray(camera, x, y, width, height);
    const scene::SceneTransforms transforms(document);
    scene::EntityId selected = 0;
    float nearest = ray.limit;
    for (std::size_t index = 0; index < document.objects.size(); ++index) {
        const auto &object = document.objects[index];
        const float distance = object_hit(ray, object, transforms.world(index));
        if (distance < nearest) {
            nearest = distance;
            selected = object.id;
        }
    }
    return selected;
}

std::optional<XMFLOAT3> ground_point(const scene::Camera &camera, float x, float y, float width, float height,
                                    float elevation) {
    return viewport_plane_point(camera, {x, y}, {width, height}, {0, elevation, 0}, {0, 1, 0});
}

std::optional<XMFLOAT3> viewport_plane_point(const scene::Camera &camera, XMFLOAT2 pixel, XMFLOAT2 viewport,
                                            XMFLOAT3 point, XMFLOAT3 normal) {
    if (viewport.x <= 0 || viewport.y <= 0) {
        return std::nullopt;
    }
    const Ray ray = viewport_ray(camera, pixel.x, pixel.y, viewport.x, viewport.y);
    const auto direction = XMLoadFloat3(&ray.direction);
    const auto origin = XMLoadFloat3(&ray.origin);
    const auto plane_normal = XMLoadFloat3(&normal);
    const auto denominator = XMVectorGetX(XMVector3Dot(direction, plane_normal));
    if (std::abs(denominator) < 1e-5f) {
        return std::nullopt;
    }
    const float distance = XMVectorGetX(XMVector3Dot(XMLoadFloat3(&point) - origin, plane_normal)) / denominator;
    if (!(distance > 0 && distance < ray.limit)) {
        return std::nullopt;
    }
    XMFLOAT3 result;
    XMStoreFloat3(&result, origin + direction * distance);
    return result;
}

std::wstring wide(std::string_view text) {
    if (text.empty()) {
        return {};
    }
    const int count = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring converted(count, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), converted.data(), count);
    return converted;
}

std::string utf8(std::wstring_view text) {
    if (text.empty()) {
        return {};
    }
    const int count = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                          nullptr, 0, nullptr, nullptr);
    std::string converted(count, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        converted.data(), count, nullptr, nullptr);
    return converted;
}

} // namespace tajs::editor
