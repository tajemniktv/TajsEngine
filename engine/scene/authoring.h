#pragma once

#include "engine/scene/document.h"
#include "engine/assets/asset_database.h"

#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace tajs::scene
    {
    // Stable, host-independent request. An omitted value resets a resettable property.
    struct PropertyEdit
        {
        EntityId                    entity;
        std::string                 property;
        std::optional <std::string> value;
        };

    inline constexpr std::array <std::string_view, 3> local_position_properties{
            "transform.position.x",
            "transform.position.y",
            "transform.position.z"
            };
    inline constexpr std::array <std::string_view, 3> local_rotation_properties{
            "transform.rotation.x",
            "transform.rotation.y",
            "transform.rotation.z"
            };
    inline constexpr std::array <std::string_view, 3> local_scale_properties{
            "transform.scale.x",
            "transform.scale.y",
            "transform.scale.z"
            };
    inline constexpr std::array <std::string_view, 3> mesh_scale_properties{
            "static_mesh.scale.x",
            "static_mesh.scale.y",
            "static_mesh.scale.z"
            };
    inline constexpr std::array <std::string_view, 3> light_color_properties{
            "light.color.r",
            "light.color.g",
            "light.color.b"
            };
    inline constexpr std::array <std::string_view, 3> light_direction_properties{
            "light.direction.x",
            "light.direction.y",
            "light.direction.z"
            };

    struct StaticMeshProperty
        {
        std::string_view            key;
        std::string_view            label;
        bool StaticMeshComponent::* field;
        bool                        default_value;
        };

    inline constexpr std::array static_mesh_properties{
            StaticMeshProperty{.key = "static_mesh.visible", .label = "Visible", .field = &StaticMeshComponent::visible, .default_value = true},
            StaticMeshProperty{.key = "static_mesh.casts_shadows", .label = "Cast shadows", .field = &StaticMeshComponent::casts_shadows, .default_value = true},
            StaticMeshProperty{
                    .key = "static_mesh.collision_enabled",
                    .label = "Use shared collision",
                    .field = &StaticMeshComponent::collision_enabled,
                    .default_value = true
                    },
            };

    bool          apply_property_edit(LevelDocument & document, PropertyEdit const & edit);
    bool          apply_property_edits(LevelDocument & document, std::span <PropertyEdit const> edits);
    MaterialValue parse_material_parameter(MaterialProperty property, std::string_view value);
    bool          set_entity_name(LevelDocument & document, EntityId entity, std::string_view name);
    bool          set_local_position_component(LevelDocument & document, EntityId entity, unsigned component, std::string_view distance);

    enum class EntityTemplate { Group, Box, Column, PointLight, SpotLight };

    EntityId create_entity(
            LevelDocument &         document,
            assets::AssetDatabase & database,
            EntityTemplate          kind,
            DirectX::XMFLOAT3       position
            );
    EntityId place_asset(
            LevelDocument &               document,
            assets::AssetDatabase const & database,
            assets::AssetId               id,
            DirectX::XMFLOAT3             position = {}
            );
    void set_level_camera(LevelDocument & document, Camera camera);
    void set_level_environment(LevelDocument & document, assets::AssetDatabase const & database, Environment environment);
    void set_camera_clip(LevelDocument & document, bool near_plane, float meters);
    void reset_level_settings(LevelDocument & document, RenderSettings const & defaults);

    enum class AssetOperation
        {
        Create, Duplicate, Rename, Move, Delete, UpdateComposition, SetMaterialParent, SetMaterialParameter,
        SetMaterialTexture, SetMeshSlotMaterial, SetMeshCollision, SetMeshBuildSetting, SetTextureColorSpace, SetTextureCompression,
        SetTextureMipmaps, CreateSlotInstance, AssignMaterial
        };

    struct AssetEdit
        {
        AssetOperation                              operation;
        assets::AssetId                             asset{}, reference{};
        assets::AssetKind                           kind = assets::AssetKind::StaticMesh;
        std::string                                 property{};
        std::optional <std::string>                 value{};
        unsigned                                    slot   = 0;
        EntityId                                    entity = 0;
        std::optional <assets::AssetTextureBinding> texture{};
        assets::CompositionRole                     role = assets::CompositionRole::Blueprint;
        };

    struct AssetEditResult
        {
        assets::AssetId selected;
        bool            changed       = true;
        bool            affects_world = false;
        bool            level_changed = false;
        };

    AssetEditResult apply_asset_edit(LevelDocument & document, assets::AssetDatabase & database, AssetEdit const & edit);
    } // namespace tajs::scene
