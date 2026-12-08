#pragma once

#include "engine/entity_graph/entity_graph.h"

namespace tajs::assets {
struct MeshAsset;
}

namespace tajs::scene {
struct LevelDocument : EntityWorld {
    EntityId active_camera = 0;
    EntityId active_environment = 0;
    EntityId active_sun = 0;
};

struct Bounds {
    DirectX::XMFLOAT3 min;
    DirectX::XMFLOAT3 max;
};

LevelDocument create_default_level(Camera camera = {});
void remove_entity(LevelDocument& document, EntityId entity);
Bounds mesh_bounds(assets::MeshAsset const& mesh, DirectX::FXMMATRIX transform, bool cylindrical_bounds = false);
bool is_gltf(std::filesystem::path const& path);
// Validate active Level selectors along with the reusable graph.
EntityTransforms validate_level(LevelDocument const& document, TransformValidation validation = TransformValidation::Invertible);
} // namespace tajs::scene
