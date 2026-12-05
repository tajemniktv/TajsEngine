#pragma once

#include "engine/scene/document.h"
#include "engine/assets/native_import.h"

#include <optional>
#include <string>
#include <string_view>

namespace tajs::scene {

// Stable, host-independent request. An omitted value resets a resettable property.
struct PropertyEdit {
    EntityId entity;
    std::string property;
    std::optional<std::string> value;
};

inline constexpr std::array<std::string_view, 3> local_position_properties{
    "transform.position.x", "transform.position.y", "transform.position.z"
};
inline constexpr std::array<std::string_view, 3> mesh_scale_properties{
    "static_mesh.scale.x", "static_mesh.scale.y", "static_mesh.scale.z"
};
inline constexpr std::array<std::string_view, 3> light_color_properties{
    "light.color.r", "light.color.g", "light.color.b"
};
inline constexpr std::array<std::string_view, 3> light_direction_properties{
    "light.direction.x", "light.direction.y", "light.direction.z"
};

struct StaticMeshProperty {
    std::string_view key;
    std::string_view label;
    bool StaticMeshComponent::*field;
    bool default_value;
};

inline constexpr std::array static_mesh_properties{
    StaticMeshProperty{"static_mesh.visible", "Visible", &StaticMeshComponent::visible, true},
    StaticMeshProperty{"static_mesh.casts_shadows", "Cast shadows", &StaticMeshComponent::casts_shadows, true},
    StaticMeshProperty{"static_mesh.collision_enabled", "Use shared collision", &StaticMeshComponent::collision_enabled, true},
};

bool apply_property_edit(SceneDocument &document, const PropertyEdit &edit);
MaterialValue parse_material_parameter(MaterialProperty property, std::string_view value);
bool set_entity_name(SceneDocument &document, EntityId entity, std::string_view name);
bool set_local_position_component(SceneDocument &document, EntityId entity, unsigned component, std::string_view distance);
enum class EntityTemplate { Group, Box, Column, PointLight, SpotLight };
EntityId create_entity(SceneDocument &document, assets::AssetDatabase &database, EntityTemplate kind,
                       DirectX::XMFLOAT3 position);
EntityId place_asset(SceneDocument &document, const assets::AssetDatabase &database, assets::AssetId asset,
                     DirectX::XMFLOAT3 position = {});
void set_level_camera(SceneDocument &document, Camera camera);
void set_level_environment(SceneDocument &document, const assets::AssetDatabase &database, Environment environment);
void set_camera_clip(SceneDocument &document, bool near_plane, float meters);
void reset_level_settings(SceneDocument &document, const RenderSettings &defaults);

using ImportPayload = std::variant<assets::GltfAsset, assets::AssetPayload>;
ImportPayload read_import_source(const std::filesystem::path &source, assets::AssetKind kind);
assets::AssetId import_source(assets::AssetDatabase &database, const std::filesystem::path &source,
                              ImportPayload payload, bool reimport);

enum class AssetOperation {
    Create, Duplicate, Rename, Move, Delete, UpdateComposition, SetMaterialParent, SetMaterialParameter,
    SetMaterialTexture, SetMeshSlotMaterial, SetMeshCollision, SetTextureColorSpace, SetTextureCompression,
    SetTextureMipmaps, CreateSlotInstance, AssignMaterial
};

struct AssetEdit {
    AssetOperation operation;
    assets::AssetId asset{}, reference{};
    assets::AssetKind kind = assets::AssetKind::StaticMesh;
    std::string property;
    std::optional<std::string> value;
    unsigned slot = 0;
    EntityId entity = 0;
    std::optional<assets::AssetTextureBinding> texture;
    assets::CompositionRole role = assets::CompositionRole::Blueprint;
};

struct AssetEditResult {
    assets::AssetId selected;
    bool changed = true;
    bool affects_world = false;
    bool level_changed = false;
};

AssetEditResult apply_asset_edit(SceneDocument &document, assets::AssetDatabase &database, const AssetEdit &edit);

} // namespace tajs::scene
