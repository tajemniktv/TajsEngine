#pragma once

#include "engine/entity_graph/scene_document.h"

namespace tajs::assets {
struct MeshAsset;
}

namespace tajs::scene {

SceneDocument create_default_scene();
SceneDocument create_default_scene(Camera camera);
void remove_entity(SceneDocument& document, EntityId entity);
Bounds mesh_bounds(assets::MeshAsset const& mesh, DirectX::FXMMATRIX transform, bool cylindrical_bounds = false);
bool is_gltf(std::filesystem::path const& path);
// Validate active Level selectors along with the reusable graph.
EntityTransforms validate_scene(SceneDocument const& document, TransformValidation validation = TransformValidation::Invertible);
} // namespace tajs::scene
