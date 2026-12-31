#pragma once

#include "engine/scene/document.h"
#include "engine/assets/asset_database.h"
#include "engine/assets/primitive_mesh.h"
#include "engine/scene/component_edit.h"

#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace tajs::scene {
// Stable, host-independent request. An omitted value resets a resettable property.
struct PropertyEdit {
    EntityId                   entity;
    std::string                property;
    std::optional<std::string> value;
};

inline constexpr std::array<std::string_view, 3> local_position_properties{"transform.position.x", "transform.position.y",
                                                                           "transform.position.z"};
inline constexpr std::array<std::string_view, 3> local_rotation_properties{"transform.rotation.x", "transform.rotation.y",
                                                                           "transform.rotation.z"};
inline constexpr std::array<std::string_view, 3> local_scale_properties{"transform.scale.x", "transform.scale.y", "transform.scale.z"};
inline constexpr std::array<std::string_view, 3> light_color_properties{"light.color.r", "light.color.g", "light.color.b"};
inline constexpr std::array<std::string_view, 3> camera_absorption_properties{"camera.medium_absorption.r", "camera.medium_absorption.g",
                                                                              "camera.medium_absorption.b"};
inline constexpr std::array<std::string_view, 3> camera_scattering_properties{"camera.medium_scattering.r", "camera.medium_scattering.g",
                                                                              "camera.medium_scattering.b"};

struct StaticMeshProperty {
    std::string_view key;
    std::string_view label;
    bool StaticMeshComponent::* field;
    bool                        default_value;
};

inline constexpr std::array static_mesh_properties{
    StaticMeshProperty{.key = "static_mesh.visible", .label = "Visible", .field = &StaticMeshComponent::visible, .default_value = true},
    StaticMeshProperty{
        .key = "static_mesh.casts_shadows", .label = "Cast shadows", .field = &StaticMeshComponent::casts_shadows, .default_value = true},
    StaticMeshProperty{.key = "static_mesh.collision_enabled",
                       .label = "Use shared collision",
                       .field = &StaticMeshComponent::collision_enabled,
                       .default_value = true},
};

struct ParticleProperty {
    std::string_view key;
    std::string_view label;
    float ParticleEmitterComponent::* field;
    bool                              distance = false;
};
inline constexpr std::array particle_properties{
    ParticleProperty{"particles.lifetime_s", "Lifetime (s)", &ParticleEmitterComponent::lifetime_s},
    ParticleProperty{"particles.radius_m", "Radius", &ParticleEmitterComponent::radius_m, true},
    ParticleProperty{"particles.width_m", "Spawn width", &ParticleEmitterComponent::width_m, true},
    ParticleProperty{"particles.wind_x_mps", "Wind X (m/s)", &ParticleEmitterComponent::wind_x_mps},
    ParticleProperty{"particles.wind_z_mps", "Wind Z (m/s)", &ParticleEmitterComponent::wind_z_mps},
    ParticleProperty{"particles.scatter_mps", "Scatter (m/s)", &ParticleEmitterComponent::scatter_mps},
    ParticleProperty{"particles.rise_mps", "Velocity Y (m/s)", &ParticleEmitterComponent::rise_mps},
    ParticleProperty{"particles.gravity_mps2", "Gravity (m/s²)", &ParticleEmitterComponent::gravity_mps2},
    ParticleProperty{"particles.red", "Red", &ParticleEmitterComponent::red},
    ParticleProperty{"particles.green", "Green", &ParticleEmitterComponent::green},
    ParticleProperty{"particles.blue", "Blue", &ParticleEmitterComponent::blue},
    ParticleProperty{"particles.luminance", "Emission (cd/m²)", &ParticleEmitterComponent::luminance},
};

bool apply_property_edit(EntityWorld& document, PropertyEdit const& edit);
bool apply_property_edits(EntityWorld& document, std::span<PropertyEdit const> edits);
bool set_entity_name(EntityWorld& document, EntityId entity, std::string_view name);
bool set_local_position_component(EntityWorld& document, EntityId entity, unsigned component, std::string_view distance);

enum class EntityTemplate {
    Group,
    Box,
    Column,
    PointLight,
    AreaLight,
    SpotLight,
    DirectionalLight,
    Camera,
    Environment,
    Plane,
    Sphere,
    Cylinder,
    Cone,
    Capsule,
    Terrain,
    DataLayer,
    ParticleEmitter,
    ClothPanel
};

struct EntityTemplateDescriptor {
    EntityTemplate                       kind;
    std::string_view                     key;
    std::string_view                     label{};
    std::optional<ComponentKind>         component{};
    std::optional<assets::PrimitiveKind> primitive{};
    float                                ground_clearance_m = 0.F;
};

constexpr EntityTemplateDescriptor component_entity_template(EntityTemplate kind, ComponentKind component) {
    auto const& descriptor = component_descriptor(component);
    return {kind, descriptor.key, descriptor.label, component};
}

constexpr EntityTemplateDescriptor primitive_entity_template(EntityTemplate kind, assets::PrimitiveKind primitive) {
    auto const& descriptor = assets::primitive_descriptor(primitive);
    return {kind, descriptor.key, descriptor.label, ComponentKind::StaticMesh, primitive, -descriptor.minimum.y};
}

inline constexpr std::array entity_template_descriptors{
    EntityTemplateDescriptor{EntityTemplate::Group, "empty", "Empty Entity"},
    primitive_entity_template(EntityTemplate::Box, assets::PrimitiveKind::Box),
    primitive_entity_template(EntityTemplate::Column, assets::PrimitiveKind::Column),
    component_entity_template(EntityTemplate::PointLight, ComponentKind::PointLight),
    component_entity_template(EntityTemplate::AreaLight, ComponentKind::AreaLight),
    component_entity_template(EntityTemplate::SpotLight, ComponentKind::SpotLight),
    component_entity_template(EntityTemplate::DirectionalLight, ComponentKind::DirectionalLight),
    component_entity_template(EntityTemplate::Camera, ComponentKind::Camera),
    component_entity_template(EntityTemplate::Environment, ComponentKind::Environment),
    primitive_entity_template(EntityTemplate::Plane, assets::PrimitiveKind::Plane),
    primitive_entity_template(EntityTemplate::Sphere, assets::PrimitiveKind::Sphere),
    primitive_entity_template(EntityTemplate::Cylinder, assets::PrimitiveKind::Cylinder),
    primitive_entity_template(EntityTemplate::Cone, assets::PrimitiveKind::Cone),
    primitive_entity_template(EntityTemplate::Capsule, assets::PrimitiveKind::Capsule),
    component_entity_template(EntityTemplate::Terrain, ComponentKind::Terrain),
    component_entity_template(EntityTemplate::DataLayer, ComponentKind::DataLayer),
    component_entity_template(EntityTemplate::ParticleEmitter, ComponentKind::ParticleEmitter),
    component_entity_template(EntityTemplate::ClothPanel, ComponentKind::ClothPanel),
};

EntityId create_entity(EntityWorld& document, assets::AssetDatabase& database, EntityTemplate kind, DirectX::XMFLOAT3 position);
EntityId create_entity(SceneDocument& document, assets::AssetDatabase& database, EntityTemplate kind, DirectX::XMFLOAT3 position);
// Duplicate an authored subtree in one transaction, retaining shared asset and Composition references.
// The new root keeps its parent and affine placement. Only persistent EntityRecord components are
// duplicated; transient extension components on existing entities survive the staged world replacement.
// Resolved projections and inherited members must be edited at their source or detached first.
EntityId duplicate_entity(EntityWorld& document, EntityId root);
EntityId place_asset(EntityWorld& document, assets::AssetDatabase const& database, assets::AssetId id, DirectX::XMFLOAT3 position = {});
EntityId place_asset(SceneDocument& document, assets::AssetDatabase const& database, assets::AssetId id, DirectX::XMFLOAT3 position = {});
bool assign_entity_mesh(EntityWorld& document, assets::AssetDatabase const& database, EntityId entity, assets::AssetId mesh);
bool assign_entity_environment_texture(EntityWorld& document, assets::AssetDatabase const& database, EntityId entity,
                                       assets::AssetId texture);
void set_scene_environment(SceneDocument& document, assets::AssetDatabase const& database, Environment environment);

void replace_scene_graph(assets::AssetDatabase& database, assets::AssetId id, EntityWorld graph);

enum class AssetOperation {
    Create,
    Duplicate,
    Rename,
    Move,
    Delete,
    UpdateSceneFromSelection,
    SetMaterialParent,
    SetMaterialParameter,
    SetMaterialTexture,
    SetMeshSlotMaterial,
    SetMeshCollision,
    SetMeshBuildSetting,
    SetTerrainParameter,
    SculptTerrain,
    ImportTerrainHeightmap,
    BakeTerrainMesh,
    SetTerrainPaintMaterial,
    ImportTerrainPaintWeights,
    SetSkyParameter,
    SetTextureColorSpace,
    SetTextureCompression,
    SetTextureLimit,
    SetTextureMipmaps,
    CreateSlotInstance,
    AssignMaterial
};

struct AssetEdit {
    AssetOperation                               operation;
    assets::AssetId                              asset{}, reference{};
    assets::AssetKind                            kind = assets::AssetKind::StaticMesh;
    std::string                                  property{};
    std::optional<std::string>                   value{};
    assets::SharedCollision                      collision = assets::SharedCollision::None;
    EntityId                                     entity = 0;
    std::optional<assets::AssetTextureBinding>   texture{};
    std::optional<assets::TerrainBrush>          terrain_brush{};
    std::vector<assets::TerrainStrokePoint>      terrain_stroke{};
    std::shared_ptr<assets::TerrainSource const> terrain_stroke_source{};
    std::vector<std::size_t>                     terrain_stroke_breaks{};
    bool                                         terrain_stroke_local = false;
};

struct AssetEditResult {
    assets::AssetId selected;
    bool            changed = true;
    bool            affects_world = false;
    bool            level_changed = false;
};

[[nodiscard]] bool asset_edit_requires_graph(AssetEdit const& edit);
// Prepare an isolated texture edit. The owner still validates current bindings on replace.
[[nodiscard]] assets::Texture2DAsset edited_texture(assets::Texture2DAsset texture, AssetEdit const& edit);
// Catalog edits validate asset-to-asset dependencies. The project session checks Level references.
AssetEditResult apply_asset_edit(assets::AssetDatabase& database, AssetEdit const& edit);
AssetEditResult apply_asset_edit(EntityWorld& document, assets::AssetDatabase& database, AssetEdit const& edit);
} // namespace tajs::scene
