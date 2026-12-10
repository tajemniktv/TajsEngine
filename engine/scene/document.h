#pragma once

#include "engine/entity_graph/entity_graph.h"

namespace tajs::assets {
struct MeshAsset;
}

namespace tajs::scene {
struct TerrainFoliageInstance {
    EntityId        id = 0;
    EntityId        terrain = 0;
    assets::AssetId mesh{};
    float           x_m = 0, z_m = 0;
    float           yaw = 0;
    float           scale = 1;

    bool operator==(TerrainFoliageInstance const&) const = default;
};

inline constexpr std::size_t maximum_level_foliage = 16'384U;

struct LevelDocument : EntityWorld {
    EntityId                            active_camera = 0;
    EntityId                            active_environment = 0;
    EntityId                            active_sun = 0;
    std::vector<TerrainFoliageInstance> foliage{};
};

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
