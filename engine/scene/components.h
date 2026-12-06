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
    void validate_components(LevelDocument const & document);
    std::vector <assets::AssetId> entity_asset_references(SceneObject const & entity);
    std::vector <assets::AssetId> scene_asset_references(LevelDocument const & document);

    Camera                 evaluate_scene_camera(LevelDocument const & document);
    Camera                 evaluate_scene_camera(LevelDocument const & document, SceneTransforms const & transforms);
    Camera *               authored_camera(LevelDocument & document);
    Camera const *         authored_camera(LevelDocument const & document);
    LightComponent *       authored_sun(LevelDocument & document);
    LightComponent const * authored_sun(LevelDocument const & document);
    Environment *          authored_environment(LevelDocument & document);
    Environment const *    authored_environment(LevelDocument const & document);
    Environment const &    scene_environment(LevelDocument const & document);

    struct DirectionalLight
        {
        DirectX::XMFLOAT3 direction_to_light;
        DirectX::XMFLOAT3 color;
        float             illuminance;
        bool              shadows;
        };

    DirectionalLight evaluate_scene_sun(LevelDocument const & document, SceneTransforms const & transforms);

    assets::CompositionAsset capture_composition(LevelDocument const & document, EntityId root);
    std::vector <EntityId>   instantiate_composition(
            LevelDocument &                  document,
            assets::CompositionAsset const & composition,
            assets::AssetDatabase const &    database,
            EntityId                         parent = 0,
            DirectX::XMFLOAT3                offset = {}
            );
    } // namespace tajs::scene
