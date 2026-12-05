#pragma once

#include "engine/assets/asset_database.h"
#include "engine/scene/document.h"

namespace tajs::scene {

EntityId place_mesh(SceneDocument &document, assets::AssetId mesh, std::string name,
                    DirectX::XMFLOAT3 position = {}, EntityId parent = 0);
void set_material_slot(SceneDocument &document, EntityId entity, std::string_view slot, assets::AssetId material);
void validate_components(const SceneDocument &document);
std::vector<assets::AssetId> entity_asset_references(const SceneObject &entity);
std::vector<assets::AssetId> scene_asset_references(const SceneDocument &document);

Camera evaluate_scene_camera(const SceneDocument &document);
Camera evaluate_scene_camera(const SceneDocument &document, const SceneTransforms &transforms);
Camera *authored_camera(SceneDocument &document);
const Camera *authored_camera(const SceneDocument &document);
LightComponent *authored_sun(SceneDocument &document);
const LightComponent *authored_sun(const SceneDocument &document);
Environment *authored_environment(SceneDocument &document);
const Environment *authored_environment(const SceneDocument &document);
const Environment &scene_environment(const SceneDocument &document);

struct DirectionalLight {
    DirectX::XMFLOAT3 direction_to_light;
    DirectX::XMFLOAT3 color;
    float illuminance;
    bool shadows;
};
DirectionalLight evaluate_scene_sun(const SceneDocument &document, const SceneTransforms &transforms);

assets::PrefabAsset capture_prefab(const SceneDocument &document, EntityId root);
std::vector<EntityId> instantiate_prefab(SceneDocument &document, const assets::PrefabAsset &prefab,
                                         const assets::AssetDatabase &database, EntityId parent = 0,
                                         DirectX::XMFLOAT3 offset = {});

} // namespace tajs::scene
