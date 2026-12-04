#pragma once

#include "engine/assets/mesh_asset.h"

#include <DirectXMath.h>

#include <cstdint>
#include <filesystem>
#include <iosfwd>
#include <memory>
#include <string>
#include <vector>

namespace tajs::scene {

using EntityId = std::uint64_t;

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

enum class Shape { Box, Column, Mesh };

struct SceneObject {
    Shape shape = Shape::Box;
    std::string name;
    DirectX::XMFLOAT3 position{};
    DirectX::XMFLOAT3 size{1, 1, 1};
    assets::SurfaceMaterial material;
    EntityId id = 0; // Unassigned until the object is added to a document.
    std::shared_ptr<const assets::MeshAsset> mesh;
    std::filesystem::path mesh_source;
    std::size_t mesh_index = 0;
    DirectX::XMFLOAT4X4 mesh_basis{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
};

struct RenderSettings {
    static constexpr unsigned max_shadow_technique = 3;
    static constexpr float min_exposure_ev = -4;
    static constexpr float max_exposure_ev = 4;
    static constexpr float min_ao_radius = 0.05f;
    static constexpr float max_ao_radius = 10;
    static constexpr float min_ao_intensity = 0;
    static constexpr float max_ao_intensity = 6;
    static constexpr float min_reflection_range = 1;
    static constexpr float max_reflection_range = 100;
    static constexpr float min_reflection_strength = 0;
    static constexpr float max_reflection_strength = 1;
    static constexpr float min_shadow_filter_scale = 0.25f;
    static constexpr float max_shadow_filter_scale = 4;

    unsigned shadow_technique = 0;
    bool ambient_occlusion = true;
    bool screen_reflections = false;
    float exposure_ev = 0;
    float ao_radius = 1.15f;
    float ao_intensity = 2.4f;
    float reflection_range = 28;
    float reflection_strength = 0.35f;
    float shadow_filter_scale = 1;

    bool operator==(const RenderSettings &) const = default;
};

struct SceneDocument {
    Camera camera;
    DirectX::XMFLOAT3 direction_to_light{-0.62f, 0.95f, -0.48f};
    std::vector<SceneObject> objects;
    RenderSettings render_settings;
    EntityId next_entity_id = 1;
};

struct Bounds {
    DirectX::XMFLOAT3 min;
    DirectX::XMFLOAT3 max;
};

EntityId allocate_entity_id(SceneDocument &document);
DirectX::XMMATRIX mesh_transform(const SceneObject &object);
Bounds object_bounds(const SceneObject &object);
bool is_gltf(const std::filesystem::path &path);
SceneDocument read_scene(const std::filesystem::path &path);
void write_scene(std::ostream &target, const SceneDocument &document,
                 const std::filesystem::path &destination = {});

} // namespace tajs::scene
