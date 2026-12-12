#pragma once

#include "engine/assets/asset_database.h"
#include "engine/scene/document.h"

namespace tajs::scene {
void validate_active_components(LevelDocument const& document);

Camera evaluate_scene_camera(LevelDocument const& document);
Camera evaluate_scene_camera(LevelDocument const& document, EntityTransforms const& transforms);
Camera evaluate_entity_camera(EntityWorld const& document, EntityId entity);
Camera evaluate_entity_camera(EntityWorld const& document, EntityId entity, EntityTransforms const& transforms,
                              CameraClipping clipping = {});
EntityId select_runtime_camera(LevelDocument const& document);
CameraComponent const* authored_camera(LevelDocument const& document);
LightComponent const* authored_sun(LevelDocument const& document);
Environment const* authored_environment(LevelDocument const& document);
Environment const& scene_environment(LevelDocument const& document);
assets::ProceduralSkyParameters const* environment_sky(Environment const& environment, assets::AssetDatabase const& database);

assets::CompositionAsset capture_composition(EntityWorld const& document, EntityId root);
std::vector<EntityId> instantiate_composition(EntityWorld& document, assets::CompositionAsset const& composition,
                                              assets::AssetDatabase const& database, EntityId parent = 0, DirectX::XMFLOAT3 offset = {});
} // namespace tajs::scene
