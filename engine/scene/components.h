#pragma once

#include "engine/assets/asset_database.h"
#include "engine/scene/document.h"

namespace tajs::scene {
void validate_active_components(LevelDocument const& document);

Camera evaluate_scene_camera(LevelDocument const& document);
Camera evaluate_scene_camera(LevelDocument const& document, EntityTransforms const& transforms);
Camera evaluate_entity_camera(EntityGraph const& document, EntityId entity);
CameraComponent* authored_camera(LevelDocument& document);
CameraComponent const* authored_camera(LevelDocument const& document);
LightComponent* authored_sun(LevelDocument& document);
LightComponent const* authored_sun(LevelDocument const& document);
Environment* authored_environment(LevelDocument& document);
Environment const* authored_environment(LevelDocument const& document);
Environment const& scene_environment(LevelDocument const& document);

struct DirectionalLight {
    DirectX::XMFLOAT3 direction_to_light;
    DirectX::XMFLOAT3 color;
    float             illuminance;
    bool              shadows;
};

DirectionalLight evaluate_scene_sun(LevelDocument const& document, EntityTransforms const& transforms);

assets::CompositionAsset capture_composition(EntityGraph const& document, EntityId root);
std::vector<EntityId> instantiate_composition(EntityGraph& document, assets::CompositionAsset const& composition,
                                              assets::AssetDatabase const& database, EntityId parent = 0, DirectX::XMFLOAT3 offset = {});
} // namespace tajs::scene
