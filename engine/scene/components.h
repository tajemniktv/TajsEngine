#pragma once

#include "engine/assets/asset_database.h"
#include "engine/scene/document.h"

namespace tajs::scene
    {
    EntityId place_mesh(
            LevelDocument &   document,
            assets::AssetId   mesh,
            std::string       name,
            DirectX::XMFLOAT3 position = {},
            EntityId          parent   = 0
            );
    void set_material_slot(LevelDocument & document, EntityId entity, std::string_view slot, assets::AssetId material);
    void validate_components(const LevelDocument & document);
    std::vector <assets::AssetId> entity_asset_references(const SceneObject & entity);
    std::vector <assets::AssetId> scene_asset_references(const LevelDocument & document);

    Camera                 evaluate_scene_camera(const LevelDocument & document);
    Camera                 evaluate_scene_camera(const LevelDocument & document, const SceneTransforms & transforms);
    Camera *               authored_camera(LevelDocument & document);
    const Camera *         authored_camera(const LevelDocument & document);
    LightComponent *       authored_sun(LevelDocument & document);
    const LightComponent * authored_sun(const LevelDocument & document);
    Environment *          authored_environment(LevelDocument & document);
    const Environment *    authored_environment(const LevelDocument & document);
    const Environment &    scene_environment(const LevelDocument & document);

    struct DirectionalLight
        {
        DirectX::XMFLOAT3 direction_to_light;
        DirectX::XMFLOAT3 color;
        float             illuminance;
        bool              shadows;
        };

    DirectionalLight evaluate_scene_sun(const LevelDocument & document, const SceneTransforms & transforms);

    assets::CompositionAsset capture_composition(const LevelDocument & document, EntityId root);
    std::vector <EntityId>   instantiate_composition(
            LevelDocument &                  document,
            const assets::CompositionAsset & composition,
            const assets::AssetDatabase &    database,
            EntityId                         parent = 0,
            DirectX::XMFLOAT3                offset = {}
            );
    } // namespace tajs::scene
