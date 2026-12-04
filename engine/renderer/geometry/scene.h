#pragma once

#include "engine/renderer/materials/surface_material.h"

#include <DirectXMath.h>

#include <filesystem>
#include <iosfwd>
#include <string>
#include <vector>

namespace tajs::renderer {

struct Vertex {
    DirectX::XMFLOAT3 position;
    DirectX::XMFLOAT3 normal;
    SurfaceMaterial material;
};

struct Camera {
    static constexpr float near_clip = 0.05f;
    static constexpr float far_clip = 250.0f;

    DirectX::XMFLOAT3 position{};
    float yaw = 0;
    float pitch = 0;

    DirectX::XMVECTOR forward() const;
    DirectX::XMMATRIX view() const;
    static DirectX::XMMATRIX projection(float aspect);
    void move(float forward_distance, float right_distance, float up_distance);
    void turn(float yaw_delta, float pitch_delta);
};

enum class Shape { Box, Column };

struct SceneObject {
    Shape shape = Shape::Box;
    std::string name;
    DirectX::XMFLOAT3 position{};
    DirectX::XMFLOAT3 size{1, 1, 1};
    SurfaceMaterial material;
};

struct SceneDocument {
    Camera camera;
    DirectX::XMFLOAT3 direction_to_light{-0.62f, 0.95f, -0.48f};
    std::vector<SceneObject> objects;
};

struct Bounds {
    DirectX::XMFLOAT3 min;
    DirectX::XMFLOAT3 max;
};

struct Scene {
    std::vector<Vertex> vertices;
    Camera camera;
    DirectX::XMFLOAT3 direction_to_light{};
    DirectX::XMFLOAT3 min{};
    DirectX::XMFLOAT3 max{};
};

Bounds object_bounds(const SceneObject &object);
SceneDocument read_scene(const std::filesystem::path &path);
void write_scene(std::ostream &target, const SceneDocument &document);
Scene build_scene(const SceneDocument &document);
Scene load_scene(const std::filesystem::path &path);

} // namespace tajs::renderer
