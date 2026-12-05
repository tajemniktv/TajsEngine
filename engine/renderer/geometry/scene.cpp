#include "engine/renderer/geometry/scene.h"
#include "engine/scene/components.h"
#include "engine/scene/material_edit.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace tajs::renderer {
namespace {
using namespace DirectX;
using Point = XMFLOAT3;
constexpr std::size_t column_sides = 24;

std::size_t object_vertex_count(scene::Shape shape) {
    return shape == scene::Shape::Box ? 36 : column_sides * 12;
}

void quad(std::vector<Vertex> &vertices, const std::array<Point, 4> &positions, Point normal) {
    constexpr std::array<XMFLOAT2, 4> uv{{{0, 1}, {1, 1}, {1, 0}, {0, 0}}};
    for (const int index : {0, 1, 2, 0, 2, 3}) {
        vertices.push_back({positions[index], normal, uv[index]});
    }
}

void add_box(std::vector<Vertex> &vertices, Point center, Point size) {
    const float left = center.x - size.x / 2;
    const float right = center.x + size.x / 2;
    const float bottom = center.y - size.y / 2;
    const float top = center.y + size.y / 2;
    const float near = center.z - size.z / 2;
    const float far = center.z + size.z / 2;
    quad(vertices, {Point{left, bottom, near}, {right, bottom, near}, {right, top, near}, {left, top, near}}, {0, 0, -1});
    quad(vertices, {Point{right, bottom, far}, {left, bottom, far}, {left, top, far}, {right, top, far}}, {0, 0, 1});
    quad(vertices, {Point{left, bottom, far}, {left, bottom, near}, {left, top, near}, {left, top, far}}, {-1, 0, 0});
    quad(vertices, {Point{right, bottom, near}, {right, bottom, far}, {right, top, far}, {right, top, near}}, {1, 0, 0});
    quad(vertices, {Point{left, top, near}, {right, top, near}, {right, top, far}, {left, top, far}}, {0, 1, 0});
    quad(vertices, {Point{left, bottom, far}, {right, bottom, far}, {right, bottom, near}, {left, bottom, near}}, {0, -1, 0});
}

void add_column(std::vector<Vertex> &vertices, Point base, float radius, float height) {
    for (std::size_t side = 0; side < column_sides; ++side) {
        const float a = XM_2PI * static_cast<float>(side) / column_sides;
        const float b = XM_2PI * static_cast<float>(side + 1) / column_sides;
        const Point normal_a{std::cos(a), 0, std::sin(a)};
        const Point normal_b{std::cos(b), 0, std::sin(b)};
        const Point lower_a{base.x + normal_a.x * radius, base.y, base.z + normal_a.z * radius};
        const Point lower_b{base.x + normal_b.x * radius, base.y, base.z + normal_b.z * radius};
        const Point upper_a{lower_a.x, base.y + height, lower_a.z};
        const Point upper_b{lower_b.x, base.y + height, lower_b.z};
        const float u_a = static_cast<float>(side) / column_sides;
        const float u_b = static_cast<float>(side + 1) / column_sides;
        const XMFLOAT2 cap_a{0.5f + 0.5f * normal_a.x, 0.5f + 0.5f * normal_a.z};
        const XMFLOAT2 cap_b{0.5f + 0.5f * normal_b.x, 0.5f + 0.5f * normal_b.z};
        vertices.insert(vertices.end(), {
            {lower_a, normal_a, {u_a, 1}}, {lower_b, normal_b, {u_b, 1}}, {upper_b, normal_b, {u_b, 0}},
            {lower_a, normal_a, {u_a, 1}}, {upper_b, normal_b, {u_b, 0}}, {upper_a, normal_a, {u_a, 0}},
            {base, {0, -1, 0}, {0.5f, 0.5f}}, {lower_a, {0, -1, 0}, cap_a}, {lower_b, {0, -1, 0}, cap_b},
            {{base.x, base.y + height, base.z}, {0, 1, 0}, {0.5f, 0.5f}}, {upper_b, {0, 1, 0}, cap_b},
            {upper_a, {0, 1, 0}, cap_a}
        });
    }
}

} // namespace

std::vector<Vertex> primitive_vertices(scene::Shape shape) {
    std::vector<Vertex> vertices;
    vertices.reserve(object_vertex_count(shape));
    if (shape == scene::Shape::Box) {
        add_box(vertices, {}, {1, 1, 1});
    } else {
        add_column(vertices, {}, 1, 1);
    }
    return vertices;
}

Scene build_scene(const scene::SceneDocument &document) {
    return build_scene(document, scene::SceneTransforms(document));
}

Scene build_scene(const scene::SceneDocument &document, const scene::SceneTransforms &transforms) {
    Scene published;
    const auto sun = scene::evaluate_scene_sun(document, transforms);
    XMStoreFloat3(&published.direction_to_light, XMVector3Normalize(XMLoadFloat3(&sun.direction_to_light)));
    published.instances.reserve(document.objects.size());
    const float infinity = std::numeric_limits<float>::infinity();
    published.min = {infinity, infinity, infinity};
    published.max = {-infinity, -infinity, -infinity};
    const auto append = [&](SceneInstance instance) {
        const auto &bounds = instance.bounds;
        XMStoreFloat3(&published.min, XMVectorMin(XMLoadFloat3(&published.min), XMLoadFloat3(&bounds.min)));
        XMStoreFloat3(&published.max, XMVectorMax(XMLoadFloat3(&published.max), XMLoadFloat3(&bounds.max)));
        published.instances.push_back(std::move(instance));
    };
    for (std::size_t index = 0; index < document.objects.size(); ++index) {
        const auto &object = document.objects[index];
        if (!scene::has_geometry(object.shape)) {
            continue;
        }
        if (object.shape == scene::Shape::Mesh && (!object.mesh || object.mesh->indices.empty())) {
            throw std::invalid_argument("An imported instance requires triangle geometry.");
        }
        const auto world = transforms.world(index);
        XMFLOAT4X4 transform;
        const auto geometry = scene::geometry_transform(object, world);
        XMStoreFloat4x4(&transform, geometry);
        if (object.components.mesh_renderer) {
            if (!object.resolved_primitives || object.resolved_primitives->empty()) {
                throw std::invalid_argument("Resolve native mesh assets before publishing the scene.");
            }
            unsigned surface_index = 0;
            for (const auto &primitive : *object.resolved_primitives) {
                if (object.material_overrides.any()) scene::validate_native_material_geometry(object, primitive);
                append({object.shape, primitive.mesh, transform, scene::resolve_native_material(object, primitive),
                        scene::mesh_bounds(*primitive.mesh, geometry), object.id, surface_index++});
            }
        } else {
            append({object.shape, object.mesh, transform, object.material, scene::object_bounds(object, world), object.id});
        }
    }
    if (published.instances.empty()) {
        published.min = {-1, -1, -1};
        published.max = {1, 1, 1};
    }
    return published;
}

} // namespace tajs::renderer
