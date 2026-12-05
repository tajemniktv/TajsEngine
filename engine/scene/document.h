#pragma once

#include "engine/assets/mesh_asset.h"
#include "engine/assets/asset_id.h"
#include "engine/scene/material_property_types.h"

#include <DirectXMath.h>

#include <array>
#include <bitset>
#include <cstdint>
#include <filesystem>
#include <iosfwd>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

namespace tajs::assets {
class AssetDatabase;
}

namespace tajs::scene {

using EntityId = std::uint64_t;

struct Camera {
    static constexpr float near_clip = 0.05f;
    static constexpr float far_clip = 250.0f;

    DirectX::XMFLOAT3 position{};
    float yaw = 0;
    float pitch = 0;
    float near_distance_m = near_clip;
    float far_distance_m = far_clip;
    static constexpr float default_vertical_fov_degrees = 56.25f;
    float vertical_fov_degrees = default_vertical_fov_degrees;

    DirectX::XMVECTOR forward() const;
    DirectX::XMMATRIX view() const;
    DirectX::XMMATRIX projection(float aspect) const;
    void move(float forward_distance, float right_distance, float up_distance);
    void turn(float yaw_delta, float pitch_delta);
};

enum class Shape { Box, Column, Mesh, PointLight, SpotLight, Group };

constexpr bool is_local_light(Shape shape) {
    return shape == Shape::PointLight || shape == Shape::SpotLight;
}

constexpr bool has_geometry(Shape shape) {
    return shape == Shape::Box || shape == Shape::Column || shape == Shape::Mesh;
}

struct LocalLight {
    DirectX::XMFLOAT3 color{1, 1, 1};
    float intensity = 120; // Candela.
    float range = 12; // Meters.
    DirectX::XMFLOAT3 direction{0, -1, 0};
    float inner_degrees = 18;
    float outer_degrees = 32;
    bool shadows = true;
};

struct Environment {
    std::filesystem::path source;
    float strength = 1; // cd/m² per source unit.
    float yaw_degrees = 0;
    assets::AssetId texture;
    std::shared_ptr<const std::vector<std::uint8_t>> encoded;

    bool operator==(const Environment &) const = default;
};

struct MaterialSlotOverride {
    std::string slot;
    assets::AssetId material;
};

struct StaticMeshComponent {
    assets::AssetId mesh;
    std::vector<MaterialSlotOverride> materials;
    bool visible = true;
    bool casts_shadows = true;
    bool collision_enabled = true;
};

using MeshRendererComponent = StaticMeshComponent;

enum class LightKind { Point, Spot, Directional };
struct LightComponent {
    LightKind kind = LightKind::Point;
    LocalLight properties; // Lux for directional lights, candela for local lights.
};

struct ColliderComponent {
    enum class Kind { Box, Sphere, Mesh };
    Kind kind = Kind::Box;
    DirectX::XMFLOAT3 dimensions_m{1, 1, 1};
    assets::AssetId mesh;
};

struct ScriptComponent {
    std::filesystem::path source;
};

struct EntityComponents {
    std::optional<StaticMeshComponent> mesh_renderer;
    std::optional<LightComponent> light;
    std::optional<Camera> camera;
    std::optional<Environment> environment;
    std::optional<ColliderComponent> collider;
    std::optional<ScriptComponent> script;
};

struct ResolvedPrimitive {
    std::shared_ptr<const assets::MeshAsset> mesh;
    assets::SurfaceMaterial material;
    bool authored_outward_normals = false;
    bool cylindrical_bounds = false;
};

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
    LocalLight light;
    EntityId parent = 0; // Zero is the document root.
    DirectX::XMFLOAT4X4 local_basis{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    std::bitset<material_property_count> material_overrides;
    std::array<std::filesystem::path, material_texture_count> material_texture_sources;
    EntityComponents components;
    // Resolved publication data. Persistent references live in components.
    std::shared_ptr<const std::vector<ResolvedPrimitive>> resolved_primitives;
};

struct RenderSettings {
    static constexpr unsigned max_shadow_technique = 3;
    static constexpr float min_exposure_ev = -24;
    static constexpr float max_exposure_ev = 24;
    static constexpr float min_ao_radius = 0.0001f;
    static constexpr float max_ao_radius = 10;
    static constexpr float min_ao_intensity = 0;
    static constexpr float max_ao_intensity = 6;
    static constexpr float min_reflection_range = 0.001f;
    static constexpr float max_reflection_range = 100;
    static constexpr float min_reflection_strength = 0;
    static constexpr float max_reflection_strength = 1;
    static constexpr float min_shadow_filter_scale = 0.25f;
    static constexpr float max_shadow_filter_scale = 4;
    static constexpr unsigned default_reference_samples = 32;
    static constexpr unsigned default_reference_bounces = 3;
    static constexpr unsigned max_reference_samples = 4096;
    static constexpr unsigned max_reference_bounces = 8;
    static constexpr float min_probe_spacing = 0.25f;
    static constexpr float max_probe_spacing = 32;
    static constexpr float min_probe_radius = 0.5f;
    static constexpr float max_probe_radius = 128;
    static constexpr float min_probe_strength = 0;
    static constexpr float max_probe_strength = 4;

    unsigned shadow_technique = 0;
    bool ambient_occlusion = true;
    bool screen_reflections = false;
    float exposure_ev = 0;
    float ao_radius = 1.15f;
    float ao_intensity = 2.4f;
    float reflection_range = 28;
    float reflection_strength = 0.35f;
    float shadow_filter_scale = 1;
    bool gpu_frustum_culling = true;
    unsigned reference_samples = default_reference_samples;
    unsigned reference_bounces = default_reference_bounces;
    bool ray_ambient_occlusion = false;
    bool hybrid_reflections = false;
    bool temporal_antialiasing = false;
    bool diffuse_probes = false;
    float probe_spacing = 1.25f;
    float probe_radius = 12;
    float probe_strength = 1;

    bool operator==(const RenderSettings &) const = default;
};

inline constexpr DirectX::XMFLOAT3 default_directional_color{2.73f, 2.36f, 1.82f};
constexpr float rec709_luminance(DirectX::XMFLOAT3 color) {
    return 0.2126f * color.x + 0.7152f * color.y + 0.0722f * color.z;
}
inline constexpr float default_directional_intensity = rec709_luminance(default_directional_color);
constexpr float local_light_marker_radius = 0.25f;
inline constexpr unsigned render_setting_count = 19;
using RenderSettingMask = std::bitset<render_setting_count>;

struct SceneDocument {
    Camera camera;
    DirectX::XMFLOAT3 direction_to_light{-0.62f, 0.95f, -0.48f};
    std::vector<SceneObject> objects;
    RenderSettings render_settings;
    EntityId next_entity_id = 1;
    DirectX::XMFLOAT3 directional_color = default_directional_color;
    float directional_intensity = default_directional_intensity; // Lux.
    Environment environment;
    std::filesystem::path asset_database;
    EntityId active_camera = 0;
    EntityId active_environment = 0;
    EntityId active_sun = 0;
    // Native levels track which render settings they own. Legacy files own their full settings record.
    std::optional<RenderSettingMask> render_overrides;
};

struct Bounds {
    DirectX::XMFLOAT3 min;
    DirectX::XMFLOAT3 max;
};

// An evaluated snapshot indexed in document order. Object dimensions and imported
// mesh geometry are separate from the transforms inherited by child nodes.
class SceneTransforms {
public:
    explicit SceneTransforms(const SceneDocument &document);
    std::optional<std::size_t> index(EntityId id) const;
    DirectX::XMMATRIX world(std::size_t index) const;
    DirectX::XMFLOAT3 position(std::size_t index) const;

private:
    std::unordered_map<EntityId, std::size_t> indices_;
    std::vector<DirectX::XMFLOAT4X4> world_;
};

struct Project {
    std::string name;
    std::filesystem::path startup_scene;
    std::vector<std::filesystem::path> scenes;
    std::filesystem::path native_database;
};

EntityId allocate_entity_id(SceneDocument &document);
void reparent(SceneDocument &document, EntityId entity, EntityId parent);
void remove_entity(SceneDocument &document, EntityId entity);
void set_world_position(SceneDocument &document, EntityId entity, DirectX::XMFLOAT3 position);
bool material_property_available(const SceneObject &object, MaterialProperty property);
bool material_overridden(const SceneObject &object, MaterialProperty property);
MaterialValue material_property_value(const SceneObject &object, MaterialProperty property);
bool set_material_property(SceneDocument &document, EntityId entity, MaterialProperty property, const MaterialValue &value);
bool reset_material_property(SceneDocument &document, EntityId entity, MaterialProperty property);
const assets::TextureBinding &material_texture(const SceneObject &object, MaterialProperty property);
const std::filesystem::path &material_texture_source(const SceneObject &object, MaterialProperty property);
// An empty path explicitly clears this slot. With no UV selection, preserve the binding's sampler and UVs.
bool set_material_texture(SceneDocument &document, EntityId entity, MaterialProperty property,
                          const std::filesystem::path &source, std::optional<unsigned> texcoord = std::nullopt,
                          assets::TextureAddress address_u = assets::TextureAddress::Repeat,
                          assets::TextureAddress address_v = assets::TextureAddress::Repeat);
bool set_material_roughness(SceneDocument &document, EntityId entity, float roughness);
DirectX::XMMATRIX geometry_transform(const SceneObject &object, DirectX::FXMMATRIX node_world);
DirectX::XMMATRIX mesh_transform(const SceneObject &object);
Bounds object_bounds(const SceneObject &object);
Bounds object_bounds(const SceneObject &object, DirectX::FXMMATRIX node_world);
Bounds mesh_bounds(const assets::MeshAsset &mesh, DirectX::FXMMATRIX transform, bool cylindrical_bounds = false);
void validate_camera_clip(const Camera &camera);
void validate_directional_light(const SceneDocument &document);
void validate_local_light(Shape shape, const LocalLight &light);
void validate_environment(const Environment &environment);
bool is_gltf(const std::filesystem::path &path);
bool is_project(const std::filesystem::path &path);
Project read_project(const std::filesystem::path &path);
void write_project(std::ostream &target, const Project &project, const std::filesystem::path &destination);
SceneDocument read_scene(const std::filesystem::path &path);
SceneDocument read_scene(const std::filesystem::path &path, const assets::AssetDatabase &assets);
SceneDocument parse_scene(std::istream &source, const std::filesystem::path &location = {},
                          const assets::AssetDatabase *assets = nullptr, bool resolve_assets = true);
void validate_scene_metadata(const SceneDocument &document);
void write_scene(std::ostream &target, const SceneDocument &document,
                 const std::filesystem::path &destination = {});
void save_project_file(const std::filesystem::path &path, const Project &project);
void save_scene_file(const std::filesystem::path &path, const SceneDocument &document);

} // namespace tajs::scene
