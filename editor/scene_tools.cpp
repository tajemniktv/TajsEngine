#include "editor/scene_tools.h"

#include <DirectXCollision.h>
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>
#include <stdexcept>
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
    if (scene::is_local_light(object.shape)) {
        XMFLOAT3 center;
        XMStoreFloat3(&center, world.r[3]);
        const BoundingSphere marker{center, scene::local_light_marker_radius};
        float distance;
        return marker.Intersects(XMLoadFloat3(&ray.origin), XMLoadFloat3(&ray.direction), distance)
            ? std::max(distance, 0.0f) : std::numeric_limits<float>::infinity();
    }
    if (object.shape == scene::Shape::Group) {
        return std::numeric_limits<float>::infinity();
    }
    const auto transform = object.shape == scene::Shape::Mesh ? scene::geometry_transform(object, world) : world;
    const auto inverse = XMMatrixInverse(nullptr, transform);
    const auto direction = XMVector3TransformNormal(XMLoadFloat3(&ray.direction), inverse);
    const auto scale = XMVectorGetX(XMVector3Length(direction));
    if (!(scale > 0) || !std::isfinite(scale)) {
        return std::numeric_limits<float>::infinity();
    }
    Ray local;
    XMStoreFloat3(&local.origin, XMVector3TransformCoord(XMLoadFloat3(&ray.origin), inverse));
    XMStoreFloat3(&local.direction, direction / scale);
    local.limit = ray.limit * scale;
    switch (object.shape) {
        case scene::Shape::Box: return box_hit(local, object.size) / scale;
        case scene::Shape::Column: return column_hit(local, object.size) / scale;
        case scene::Shape::Mesh: return mesh_hit(local, *object.mesh) / scale;
        case scene::Shape::PointLight:
        case scene::Shape::SpotLight:
        case scene::Shape::Group: break;
    }
    return std::numeric_limits<float>::infinity();
}

template<class Write>
void write_atomically(const std::filesystem::path &path, const Write &write) {
    auto temporary = path;
    temporary += L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    try {
        std::ofstream target(temporary, std::ios::binary | std::ios::trunc);
        if (!target) {
            throw std::runtime_error("Could not create a temporary file in the selected directory.");
        }
        write(target);
        target.close();
        if (!target || !MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            throw std::runtime_error("Could not save to the selected file.");
        }
    } catch (...) {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        throw;
    }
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
    std::size_t written = 0;
    for (std::size_t index = 0; index < preview.objects.size(); ++index) {
        if (!result.is_hidden(index)) {
            if (written != index) {
                preview.objects[written] = std::move(preview.objects[index]);
            }
            ++written;
        }
    }
    preview.objects.resize(written);
    if (sun_hidden) {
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
    if (width <= 0 || height <= 0) {
        return std::nullopt;
    }
    const Ray ray = viewport_ray(camera, x, y, width, height);
    if (std::abs(ray.direction.y) < 1e-5f) {
        return std::nullopt;
    }
    const float distance = (elevation - camera.position.y) / ray.direction.y;
    if (distance <= 0 || distance >= ray.limit) {
        return std::nullopt;
    }
    return XMFLOAT3{ray.origin.x + ray.direction.x * distance, elevation, ray.origin.z + ray.direction.z * distance};
}

void save_scene_file(const std::filesystem::path &path, const scene::SceneDocument &document) {
    if (CompareStringOrdinal(path.extension().c_str(), -1, L".scene", -1, TRUE) != CSTR_EQUAL) {
        throw std::runtime_error("Save scenes with a .scene extension.");
    }
    write_atomically(path, [&](std::ostream &target) {
        scene::write_scene(target, document, path);
    });
}

void save_project_file(const std::filesystem::path &path, const scene::Project &project) {
    if (!scene::is_project(path)) {
        throw std::runtime_error("Save projects with a .tajsproject extension.");
    }
    write_atomically(path, [&](std::ostream &target) {
        scene::write_project(target, project, path);
    });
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
