#pragma once

#include "engine/core/asset_id.h"

#include <DirectXMath.h>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace tajs::scene {
using EntityId = std::uint64_t;

// Authored IDs use the lower half; resolved Composition members use the upper half.
inline constexpr EntityId first_composition_entity_id = EntityId{1} << 63U;

struct CompositionEntityKey {
    assets::AssetId composition{};
    EntityId        entity = 0;

    bool operator==(CompositionEntityKey const&) const = default;
};

struct CompositionPropertyOverride {
    // JSON pointer into the native entity record. A missing value removes an optional field.
    std::string                property;
    std::optional<std::string> value{};

    bool operator==(CompositionPropertyOverride const&) const = default;
};

struct CompositionEntityOverride {
    std::vector<CompositionEntityKey>        path{};
    std::vector<CompositionPropertyOverride> properties{};

    bool operator==(CompositionEntityOverride const&) const = default;
};

struct CompositionInstance {
    assets::AssetId                        source{};
    std::vector<CompositionEntityOverride> overrides{};

    bool operator==(CompositionInstance const&) const = default;
};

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

struct EntityRecord {
    std::string         name;
    DirectX::XMFLOAT3   position{};
    EntityId            id = 0;     // Unassigned until the object is added to a document.
    EntityId            parent = 0; // Zero is the document root.
    DirectX::XMFLOAT4X4 local_basis{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    // Retains the chosen Euler representation across axis edits and saves.
    std::optional<DirectX::XMFLOAT3>   authored_rotation_degrees{};
    EntityComponents                   components{};
    std::optional<CompositionInstance> composition{};
};

inline constexpr DirectX::XMFLOAT3 default_directional_color{2.73F, 2.36F, 1.82F};

constexpr float rec709_luminance(DirectX::XMFLOAT3 color) { return 0.2126F * color.x + 0.7152F * color.y + 0.0722F * color.z; }

inline constexpr float default_directional_intensity = rec709_luminance(default_directional_color);
constexpr float        local_light_marker_radius = 0.25F;
struct EntityGraph {
    std::vector<EntityRecord> objects;
    EntityId                  next_entity_id = 1;
    // Transient expanded data for editing/rendering; never a second authored document.
    bool composition_projection = false;
};

// An evaluated snapshot indexed in document order. Object dimensions and imported
// mesh geometry are separate from the transforms inherited by child nodes.
class EntityTransforms {
public:
    explicit EntityTransforms(EntityGraph const& document);
    [[nodiscard]] std::optional<std::size_t> index(EntityId id) const;
    [[nodiscard]] DirectX::XMMATRIX world(std::size_t index) const;
    [[nodiscard]] DirectX::XMFLOAT3 position(std::size_t index) const;

private:
    std::unordered_map<EntityId, std::size_t> indices_;
    std::vector<DirectX::XMFLOAT4X4>          world_;
};

EntityId allocate_entity_id(EntityGraph& document);
void reparent(EntityGraph& document, EntityId entity, EntityId parent);
void remove_entity(EntityGraph& document, EntityId entity);
void set_world_position(EntityGraph& document, EntityId entity, DirectX::XMFLOAT3 position);
void set_world_view(EntityGraph& document, EntityId entity, Camera const& view);

enum class TransformSpace { Local, World };

struct TransformValues {
    DirectX::XMFLOAT3 rotation_degrees;
    DirectX::XMFLOAT3 scale;
};

// Decompose the editable values without discarding any shear in the authored basis.
TransformValues local_transform_values(EntityRecord const& object);
bool set_local_rotation_axis(EntityGraph& document, EntityId entity, unsigned axis, float degrees);
bool set_local_scale_axis(EntityGraph& document, EntityId entity, unsigned axis, float scale);
void rotate_entity(EntityGraph& document, EntityId entity, unsigned axis, float degrees, TransformSpace space);
void scale_entity(EntityGraph& document, EntityId entity, DirectX::XMFLOAT3 factors, TransformSpace space);
DirectX::XMMATRIX transform_orientation(DirectX::FXMMATRIX affine);
// Camera, spot and directional components use the entity's local +Z axis.
DirectX::XMMATRIX forward_rotation(DirectX::FXMVECTOR forward);
void validate_camera_clip(Camera const& camera);
void validate_camera_clip(CameraComponent const& camera);
void validate_light(LightKind kind, LightProperties const& light);
void validate_environment(Environment const& environment);
EntityTransforms validate_graph(EntityGraph const& document);

struct MeshSlotReference {
    assets::AssetId mesh;
    std::string     slot;
    EntityId        entity;
    assets::AssetId material;
};

struct GraphReferences {
    std::vector<assets::AssetId>   dependencies;
    std::vector<MeshSlotReference> mesh_slots;
};

void validate_components(EntityGraph const& graph);
std::vector<assets::AssetId> entity_asset_references(EntityRecord const& entity);
std::vector<assets::AssetId> composition_override_references(CompositionInstance const& instance);
void validate_composition_instance(CompositionInstance const& instance);
std::vector<assets::AssetId> graph_asset_references(EntityGraph const& graph);
GraphReferences graph_references(EntityGraph const& graph);
EntityGraph capture_subgraph(EntityGraph const& graph, EntityId root);
EntityId place_mesh(EntityGraph& graph, assets::AssetId mesh, std::string name, DirectX::XMFLOAT3 position = {}, EntityId parent = 0);
void set_material_slot(EntityGraph& graph, EntityId entity, std::string_view slot, assets::AssetId material);
} // namespace tajs::scene
