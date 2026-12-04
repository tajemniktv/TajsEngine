#pragma once

#include <DirectXMath.h>

#include <filesystem>
#include <vector>

namespace tajs::renderer {

struct Vertex {
    DirectX::XMFLOAT3 position;
    DirectX::XMFLOAT3 normal;
    DirectX::XMFLOAT3 color;
};

struct Camera {
    DirectX::XMFLOAT3 position{};
    float yaw = 0;
    float pitch = 0;

    DirectX::XMVECTOR forward() const;
    void move(float forward_distance, float right_distance, float up_distance);
    void turn(float yaw_delta, float pitch_delta);
};

struct Scene {
    std::vector<Vertex> vertices;
    Camera camera;
    DirectX::XMFLOAT3 direction_to_light{};
    DirectX::XMFLOAT3 min{};
    DirectX::XMFLOAT3 max{};
};

Scene load_scene(const std::filesystem::path &path);

} // namespace tajs::renderer
