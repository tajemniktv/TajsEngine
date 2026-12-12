#pragma once

#include "engine/assets/asset_database.h"
#include "engine/scene/document.h"

namespace tajs::scene {
Camera evaluate_scene_camera(SceneDocument const& document);
Camera evaluate_scene_camera(SceneDocument const& document, EntityTransforms const& transforms);
Camera evaluate_entity_camera(EntityWorld const& document, EntityId entity);
Camera evaluate_entity_camera(EntityWorld const& document, EntityId entity, EntityTransforms const& transforms,
                              CameraClipping clipping = {});
EntityId select_runtime_camera(SceneDocument const& document);
CameraComponent const* authored_camera(SceneDocument const& document);
LightComponent const* authored_sun(SceneDocument const& document);
Environment const* authored_environment(SceneDocument const& document);
Environment const& scene_environment(SceneDocument const& document);
assets::ProceduralSkyParameters const* environment_sky(Environment const& environment, assets::AssetDatabase const& database);

assets::SceneAsset capture_scene(EntityWorld const& document, EntityId root);
} // namespace tajs::scene
