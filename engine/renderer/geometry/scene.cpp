#include "engine/renderer/geometry/scene.h"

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
    for (const int index : {0, 1, 2, 0, 2, 3}) {
        vertices.push_back({positions[index], normal});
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
        vertices.insert(vertices.end(), {
            {lower_a, normal_a}, {lower_b, normal_b}, {upper_b, normal_b},
            {lower_a, normal_a}, {upper_b, normal_b}, {upper_a, normal_a},
            {base, {0, -1, 0}}, {lower_a, {0, -1, 0}}, {lower_b, {0, -1, 0}},
            {{base.x, base.y + height, base.z}, {0, 1, 0}}, {upper_b, {0, 1, 0}},
            {upper_a, {0, 1, 0}}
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
    Scene scene;
    XMStoreFloat3(&scene.direction_to_light, XMVector3Normalize(XMLoadFloat3(&document.direction_to_light)));
    scene.instances.reserve(document.objects.size());
    if (std::ranges::all_of(document.objects, [](const auto &object) { return scene::is_local_light(object.shape); })) {
        scene.min = {-1, -1, -1};
        scene.max = {1, 1, 1};
        return scene;
    }
    const float infinity = std::numeric_limits<float>::infinity();
    scene.min = {infinity, infinity, infinity};
    scene.max = {-infinity, -infinity, -infinity};
    for (const auto &object : document.objects) {
        if (scene::is_local_light(object.shape)) {
            continue;
        }
        XMFLOAT4X4 transform;
        if (object.shape == scene::Shape::Mesh) {
            if (!object.mesh || object.mesh->indices.empty()) {
                throw std::invalid_argument("An imported instance requires triangle geometry.");
            }
            XMStoreFloat4x4(&transform, scene::mesh_transform(object));
        } else {
            const auto scale = object.size;
            const auto depth = object.shape == scene::Shape::Column ? scale.x : scale.z;
            XMStoreFloat4x4(&transform, XMMatrixScaling(scale.x, scale.y, depth) *
                                         XMMatrixTranslation(object.position.x, object.position.y, object.position.z));
        }
        const auto bounds = scene::object_bounds(object);
        scene.instances.push_back({object.shape, object.mesh, transform, object.material, bounds, object.id});
        XMStoreFloat3(&scene.min, XMVectorMin(XMLoadFloat3(&scene.min), XMLoadFloat3(&bounds.min)));
        XMStoreFloat3(&scene.max, XMVectorMax(XMLoadFloat3(&scene.max), XMLoadFloat3(&bounds.max)));
    }
    return scene;
}

} // namespace tajs::renderer
