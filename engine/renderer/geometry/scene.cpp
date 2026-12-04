#include "engine/renderer/geometry/scene.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <string>

namespace tajs::renderer {
namespace {
using namespace DirectX;
using Point = XMFLOAT3;
constexpr std::size_t max_vertices = 1'000'000;
constexpr std::size_t column_sides = 24;

std::size_t object_vertex_count(Shape shape) {
    return shape == Shape::Box ? 36 : column_sides * 12;
}

void quad(Scene &scene, const std::array<Point, 4> &positions, Point normal, SurfaceMaterial material) {
    for (const int index : {0, 1, 2, 0, 2, 3}) {
        scene.vertices.push_back({positions[index], normal, material});
    }
}

void add_box(Scene &scene, Point center, Point size, SurfaceMaterial material) {
    const float left = center.x - size.x / 2;
    const float right = center.x + size.x / 2;
    const float bottom = center.y - size.y / 2;
    const float top = center.y + size.y / 2;
    const float near = center.z - size.z / 2;
    const float far = center.z + size.z / 2;
    quad(scene, {Point{left, bottom, near}, {right, bottom, near}, {right, top, near}, {left, top, near}}, {0, 0, -1}, material);
    quad(scene, {Point{right, bottom, far}, {left, bottom, far}, {left, top, far}, {right, top, far}}, {0, 0, 1}, material);
    quad(scene, {Point{left, bottom, far}, {left, bottom, near}, {left, top, near}, {left, top, far}}, {-1, 0, 0}, material);
    quad(scene, {Point{right, bottom, near}, {right, bottom, far}, {right, top, far}, {right, top, near}}, {1, 0, 0}, material);
    quad(scene, {Point{left, top, near}, {right, top, near}, {right, top, far}, {left, top, far}}, {0, 1, 0}, material);
    quad(scene, {Point{left, bottom, far}, {right, bottom, far}, {right, bottom, near}, {left, bottom, near}}, {0, -1, 0}, material);
}

void add_column(Scene &scene, Point base, float radius, float height, SurfaceMaterial material) {
    for (std::size_t side = 0; side < column_sides; ++side) {
        const float a = XM_2PI * static_cast<float>(side) / column_sides;
        const float b = XM_2PI * static_cast<float>(side + 1) / column_sides;
        const Point normal_a{std::cos(a), 0, std::sin(a)};
        const Point normal_b{std::cos(b), 0, std::sin(b)};
        const Point lower_a{base.x + normal_a.x * radius, base.y, base.z + normal_a.z * radius};
        const Point lower_b{base.x + normal_b.x * radius, base.y, base.z + normal_b.z * radius};
        const Point upper_a{lower_a.x, base.y + height, lower_a.z};
        const Point upper_b{lower_b.x, base.y + height, lower_b.z};
        scene.vertices.insert(scene.vertices.end(), {
            {lower_a, normal_a, material}, {lower_b, normal_b, material}, {upper_b, normal_b, material},
            {lower_a, normal_a, material}, {upper_b, normal_b, material}, {upper_a, normal_a, material},
            {base, {0, -1, 0}, material}, {lower_a, {0, -1, 0}, material}, {lower_b, {0, -1, 0}, material},
            {{base.x, base.y + height, base.z}, {0, 1, 0}, material}, {upper_b, {0, 1, 0}, material},
            {upper_a, {0, 1, 0}, material}
        });
    }
}

Point read_point(std::istream &input) {
    Point point{};
    if (!(input >> point.x >> point.y >> point.z) ||
        !std::isfinite(point.x) || !std::isfinite(point.y) || !std::isfinite(point.z)) {
        throw std::runtime_error("Expected three finite numbers.");
    }
    return point;
}

Point read_color(std::istream &input) {
    const auto color = read_point(input);
    if (std::min({color.x, color.y, color.z}) < 0 || std::max({color.x, color.y, color.z}) > 1) {
        throw std::runtime_error("Color components must be between 0 and 1.");
    }
    return color;
}

void write_point(std::ostream &target, Point value) {
    target << value.x << ' ' << value.y << ' ' << value.z;
}

void read_surface(std::istream &input, SurfaceMaterial &material) {
    std::string option;
    if (!(input >> option) || option != "surface") {
        throw std::runtime_error("Expected surface roughness and metallic.");
    }
    if (!(input >> material.roughness >> material.metallic) ||
        !std::isfinite(material.roughness) || !std::isfinite(material.metallic) ||
        std::min(material.roughness, material.metallic) < 0 ||
        std::max(material.roughness, material.metallic) > 1) {
        throw std::runtime_error("Roughness and metallic must be between 0 and 1.");
    }
}
} // namespace

DirectX::XMVECTOR Camera::forward() const {
    const float horizontal = std::cos(pitch);
    return XMVectorSet(std::sin(yaw) * horizontal, std::sin(pitch), std::cos(yaw) * horizontal, 0);
}

DirectX::XMMATRIX Camera::view() const {
    return XMMatrixLookToLH(XMLoadFloat3(&position), forward(), XMVectorSet(0, 1, 0, 0));
}

DirectX::XMMATRIX Camera::projection(float aspect) {
    return XMMatrixPerspectiveFovLH(XM_PIDIV4 * 1.25f, aspect, near_clip, far_clip);
}

void Camera::move(float forward_distance, float right_distance, float up_distance) {
    const auto right = XMVectorSet(std::cos(yaw), 0, -std::sin(yaw), 0);
    const auto offset = forward() * forward_distance + right * right_distance +
                        XMVectorSet(0, up_distance, 0, 0);
    XMStoreFloat3(&position, XMLoadFloat3(&position) + offset);
}

void Camera::turn(float yaw_delta, float pitch_delta) {
    yaw = std::remainder(yaw + yaw_delta, XM_2PI);
    pitch = std::clamp(pitch + pitch_delta, -1.55f, 1.55f);
}

SceneDocument read_scene(const std::filesystem::path &path) {
    std::ifstream source(path);
    if (!source) {
        throw std::runtime_error("Could not open the scene file.");
    }
    SceneDocument document;
    bool has_camera = false;
    bool has_light = false;
    std::size_t vertex_count = 0;
    std::string line;
    unsigned line_number = 0;
    while (std::getline(source, line)) {
        ++line_number;
        std::istringstream input(line);
        input.imbue(std::locale::classic());
        std::string kind;
        if (!(input >> kind) || kind.starts_with('#')) {
            continue;
        }
        try {
            if (kind == "camera") {
                document.camera.position = read_point(input);
                const Point target = read_point(input);
                const auto direction = XMLoadFloat3(&target) - XMLoadFloat3(&document.camera.position);
                if (XMVectorGetX(XMVector3LengthSq(direction)) < 0.000001f) {
                    throw std::runtime_error("Camera position and target must differ.");
                }
                Point unit{};
                XMStoreFloat3(&unit, XMVector3Normalize(direction));
                document.camera.turn(std::atan2(unit.x, unit.z), std::asin(std::clamp(unit.y, -1.0f, 1.0f)));
                if (has_camera) {
                    throw std::runtime_error("A scene has one default camera.");
                }
                has_camera = true;
            } else if (kind == "light") {
                const Point direction = read_point(input);
                if (has_light || XMVectorGetX(XMVector3LengthSq(XMLoadFloat3(&direction))) < 0.000001f) {
                    throw std::runtime_error("Expected one nonzero light direction.");
                }
                document.direction_to_light = direction;
                has_light = true;
            } else if (kind == "box") {
                const auto center = read_point(input);
                const auto size = read_point(input);
                if (std::min({size.x, size.y, size.z}) <= 0) {
                    throw std::runtime_error("Box dimensions must be positive.");
                }
                document.objects.push_back({Shape::Box, {}, center, size, {read_color(input)}});
            } else if (kind == "column") {
                const Point base = read_point(input);
                float radius;
                float height;
                if (!(input >> radius >> height) || !std::isfinite(radius) || !std::isfinite(height) ||
                    radius <= 0 || height <= 0) {
                    throw std::runtime_error("Column radius and height must be finite and positive.");
                }
                document.objects.push_back({Shape::Column, {}, base, {radius, height, radius}, {read_color(input)}});
            } else {
                throw std::runtime_error("Unknown scene statement.");
            }
            input >> std::ws;
            if (kind == "box" || kind == "column") {
                vertex_count += object_vertex_count(document.objects.back().shape);
                if (vertex_count > max_vertices) {
                    throw std::runtime_error("The scene exceeds the renderer's vertex limit.");
                }
                if (input.peek() == '"') {
                    if (!(input >> std::quoted(document.objects.back().name))) {
                        throw std::runtime_error("Expected a closing quote for the object name.");
                    }
                    input >> std::ws;
                }
                if (input.peek() != '#' && input.peek() != std::char_traits<char>::eof()) {
                    read_surface(input, document.objects.back().material);
                    input >> std::ws;
                }
            }
            if (input.peek() != '#' && input.peek() != std::char_traits<char>::eof()) {
                throw std::runtime_error("Unexpected values at end of line.");
            }
        } catch (const std::runtime_error &error) {
            throw std::runtime_error(std::format("Scene line {}: {}", line_number, error.what()));
        }
    }
    if (source.bad()) {
        throw std::runtime_error("Could not finish reading the scene.");
    }
    if (!has_camera || !has_light) {
        throw std::runtime_error("A scene needs a camera and a light.");
    }
    return document;
}

void write_scene(std::ostream &target, const SceneDocument &document) {
    target.imbue(std::locale::classic());
    target << std::setprecision(std::numeric_limits<float>::max_digits10) << "camera ";
    write_point(target, document.camera.position);
    target << "   ";
    Point look_target;
    XMStoreFloat3(&look_target, XMLoadFloat3(&document.camera.position) + document.camera.forward());
    write_point(target, look_target);
    target << "\nlight ";
    write_point(target, document.direction_to_light);
    target << "\n\n";
    for (const auto &object : document.objects) {
        target << (object.shape == Shape::Box ? "box " : "column ");
        write_point(target, object.position);
        target << "   ";
        if (object.shape == Shape::Box) {
            write_point(target, object.size);
        } else {
            target << object.size.x << ' ' << object.size.y;
        }
        target << "   ";
        write_point(target, object.material.base_color);
        if (!object.name.empty()) {
            target << "   " << std::quoted(object.name);
        }
        if (object.material.roughness != SurfaceMaterial{}.roughness || object.material.metallic != 0) {
            target << "   surface " << object.material.roughness << ' ' << object.material.metallic;
        }
        target << '\n';
    }
}

Bounds object_bounds(const SceneObject &object) {
    const auto [x, y, z] = object.position;
    const auto [width, height, depth] = object.size;
    if (object.shape == Shape::Column) {
        return {{x - width, y, z - width}, {x + width, y + height, z + width}};
    }
    return {{x - width / 2, y - height / 2, z - depth / 2}, {x + width / 2, y + height / 2, z + depth / 2}};
}

Scene build_scene(const SceneDocument &document) {
    Scene scene;
    scene.camera = document.camera;
    XMStoreFloat3(&scene.direction_to_light, XMVector3Normalize(XMLoadFloat3(&document.direction_to_light)));
    std::size_t vertex_count = 0;
    for (const auto &object : document.objects) {
        vertex_count += object_vertex_count(object.shape);
        if (vertex_count > max_vertices) {
            throw std::runtime_error("The scene exceeds the renderer's vertex limit.");
        }
    }
    scene.vertices.reserve(vertex_count);
    if (document.objects.empty()) {
        scene.min = {-1, -1, -1};
        scene.max = {1, 1, 1};
        return scene;
    }
    const float infinity = std::numeric_limits<float>::infinity();
    scene.min = {infinity, infinity, infinity};
    scene.max = {-infinity, -infinity, -infinity};
    for (const auto &object : document.objects) {
        if (object.shape == Shape::Box) {
            add_box(scene, object.position, object.size, object.material);
        } else {
            add_column(scene, object.position, object.size.x, object.size.y, object.material);
        }
        const auto bounds = object_bounds(object);
        XMStoreFloat3(&scene.min, XMVectorMin(XMLoadFloat3(&scene.min), XMLoadFloat3(&bounds.min)));
        XMStoreFloat3(&scene.max, XMVectorMax(XMLoadFloat3(&scene.max), XMLoadFloat3(&bounds.max)));
    }
    return scene;
}

Scene load_scene(const std::filesystem::path &path) {
    return build_scene(read_scene(path));
}

} // namespace tajs::renderer
