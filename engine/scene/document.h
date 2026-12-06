#pragma once

#include "engine/assets/mesh_asset.h"
#include "engine/assets/asset_id.h"

#include <DirectXMath.h>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace tajs::scene {
using EntityId = std::uint64_t;

struct Camera {
    static constexpr float near_clip = 0.05F;
    static constexpr float far_clip = 250.0F;

    DirectX::XMFLOAT3      position{};
    float                  yaw = 0;
    float                  pitch = 0;
    float                  near_distance_m = near_clip;
    float                  far_distance_m = far_clip;
    static constexpr float default_vertical_fov_degrees = 56.25F;
    float                  vertical_fov_degrees = default_vertical_fov_degrees;

    [[nodiscard]] DirectX::XMVECTOR forward() const;
    [[nodiscard]] DirectX::XMMATRIX view() const;
    [[nodiscard]] DirectX::XMMATRIX projection(float aspect) const;
    void move(float forward_distance, float right_distance, float up_distance);
    void turn(float yaw_delta, float pitch_delta);
};

struct CameraComponent {
    float near_distance_m = Camera::near_clip;
    float far_distance_m = Camera::far_clip;
    float vertical_fov_degrees = Camera::default_vertical_fov_degrees;
};

struct LightProperties {
    DirectX::XMFLOAT3 color{1, 1, 1};
    float             intensity = 120; // Candela.
    float             range = 12;      // Meters.
    float             inner_degrees = 18;
    float             outer_degrees = 32;
    bool              shadows = true;
};

struct Environment {
    float           strength = 1; // cd/m² per source unit.
    float           yaw_degrees = 0;
    assets::AssetId texture;

    bool operator==(Environment const&) const = default;
};

struct MaterialSlotOverride {
    std::string     slot;
    assets::AssetId material;
};

struct StaticMeshComponent {
    assets::AssetId                   mesh;
    std::vector<MaterialSlotOverride> materials{};
    bool                              visible = true;
    bool                              casts_shadows = true;
    bool                              collision_enabled = true;
};

enum class LightKind { Point, Spot, Directional };

constexpr bool is_local_light(LightKind const kind) { return kind == LightKind::Point || kind == LightKind::Spot; }

struct LightComponent {
    LightKind       kind = LightKind::Point;
    LightProperties properties{}; // Lux for directional lights, candela for local lights.
};

struct ColliderComponent {
    enum class Kind { Box, Sphere, Mesh };

    Kind              kind = Kind::Box;
    DirectX::XMFLOAT3 dimensions_m{1, 1, 1};
    assets::AssetId   mesh;
};

struct ScriptComponent {
    std::filesystem::path source;
};

struct EntityComponents {
    std::optional<StaticMeshComponent> static_mesh;
    std::optional<LightComponent>      light;
    std::optional<CameraComponent>     camera;
    std::optional<Environment>         environment;
    std::optional<ColliderComponent>   collider;
    std::optional<ScriptComponent>     script;
};

struct SceneObject {
    std::string         name;
    DirectX::XMFLOAT3   position{};
    EntityId            id = 0;     // Unassigned until the object is added to a document.
    EntityId            parent = 0; // Zero is the document root.
    DirectX::XMFLOAT4X4 local_basis{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    EntityComponents    components{};
};

inline constexpr DirectX::XMFLOAT3 default_directional_color{2.73F, 2.36F, 1.82F};

constexpr float rec709_luminance(DirectX::XMFLOAT3 color) { return 0.2126F * color.x + 0.7152F * color.y + 0.0722F * color.z; }

inline constexpr float default_directional_intensity = rec709_luminance(default_directional_color);
constexpr float        local_light_marker_radius = 0.25F;
struct LevelDocument {
    std::vector<SceneObject> objects;
    EntityId                 next_entity_id = 1;
    EntityId                 active_camera = 0;
    EntityId                 active_environment = 0;
    EntityId                 active_sun = 0;
};

struct Bounds {
    DirectX::XMFLOAT3 min;
    DirectX::XMFLOAT3 max;
};

// An evaluated snapshot indexed in document order. Object dimensions and imported
// mesh geometry are separate from the transforms inherited by child nodes.
class SceneTransforms {
public:
    explicit SceneTransforms(LevelDocument const& document);
    [[nodiscard]] std::optional<std::size_t> index(EntityId id) const;
    [[nodiscard]] DirectX::XMMATRIX world(std::size_t index) const;
    [[nodiscard]] DirectX::XMFLOAT3 position(std::size_t index) const;

private:
    std::unordered_map<EntityId, std::size_t> indices_;
    std::vector<DirectX::XMFLOAT4X4>          world_;
};

LevelDocument create_default_level(Camera camera = {});
EntityId allocate_entity_id(LevelDocument& document);
void reparent(LevelDocument& document, EntityId entity, EntityId parent);
void remove_entity(LevelDocument& document, EntityId entity);
void set_world_position(LevelDocument& document, EntityId entity, DirectX::XMFLOAT3 position);
void set_world_view(LevelDocument& document, EntityId entity, Camera const& view);

enum class TransformSpace { Local, World };

struct TransformValues {
    DirectX::XMFLOAT3 rotation_degrees;
    DirectX::XMFLOAT3 scale;
};

// Decompose the editable values without discarding any shear in the authored basis.
TransformValues local_transform_values(SceneObject const& object);
bool set_local_rotation_axis(LevelDocument& document, EntityId entity, unsigned axis, float degrees);
bool set_local_scale_axis(LevelDocument& document, EntityId entity, unsigned axis, float scale);
void rotate_entity(LevelDocument& document, EntityId entity, unsigned axis, float degrees, TransformSpace space);
void scale_entity(LevelDocument& document, EntityId entity, DirectX::XMFLOAT3 factors, TransformSpace space);
DirectX::XMMATRIX transform_orientation(DirectX::FXMMATRIX affine);
// Camera, spot and directional components use the entity's local +Z axis.
DirectX::XMMATRIX forward_rotation(DirectX::FXMVECTOR forward);
Bounds mesh_bounds(assets::MeshAsset const& mesh, DirectX::FXMMATRIX transform, bool cylindrical_bounds = false);
void validate_camera_clip(Camera const& camera);
void validate_camera_clip(CameraComponent const& camera);
void validate_light(LightKind kind, LightProperties const& light);
void validate_environment(Environment const& environment);
bool is_gltf(std::filesystem::path const& path);
SceneTransforms validate_scene_metadata(LevelDocument const& document);
} // namespace tajs::scene
