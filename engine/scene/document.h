#pragma once

#include "engine/entity_graph/scene_document.h"

namespace tajs::assets {
struct MeshAsset;
}

namespace tajs::scene {
using LevelDocument = SceneDocument;

struct Bounds {
    DirectX::XMFLOAT3 min;
    DirectX::XMFLOAT3 max;
};

LevelDocument create_default_level(Camera camera = {});
void remove_entity(LevelDocument& document, EntityId entity);
void validate_level_foliage(LevelDocument const& document);
std::vector<assets::AssetId> graph_asset_references(LevelDocument const& document);
Bounds mesh_bounds(assets::MeshAsset const& mesh, DirectX::FXMMATRIX transform, bool cylindrical_bounds = false);
bool is_gltf(std::filesystem::path const& path);
// Validate active Level selectors along with the reusable graph.
EntityTransforms validate_level(LevelDocument const& document, TransformValidation validation = TransformValidation::Invertible);
} // namespace tajs::scene
