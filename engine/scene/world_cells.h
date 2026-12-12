#pragma once

#include "engine/scene/authoring.h"

#include <unordered_set>

namespace tajs::scene {
inline constexpr std::size_t default_world_cell_budget = 32U * 1024U * 1024U;

std::size_t terrain_cell_bytes(assets::StaticMeshAsset const& mesh);
assets::StaticMeshAsset const* entity_mesh(EntityWorld const& graph, assets::AssetDatabase const& database, EntityId entity);
std::shared_ptr<assets::StaticMeshAsset const> terrain_data(EntityWorld const& graph, assets::AssetDatabase const& database,
                                                            EntityId entity);
assets::AssetId save_terrain_asset(EntityWorld const& graph, assets::AssetDatabase& database, EntityId entity, std::string name,
                                   std::filesystem::path folder = {});

struct WorldCellSelection {
    std::unordered_set<EntityId> excluded{};
    std::vector<EntityId>        distant_cells{}; // Nonresident regions outside the focus, nearest first.
    std::size_t                  resident_bytes = 0;
    std::size_t                  terrain_bytes = 0;
    std::size_t                  resident_cells = 0;
    [[nodiscard]] bool contains(EntityId entity) const { return !excluded.contains(entity); }
};

struct WorldCell {
    EntityId                 id;
    Bounds                   bounds;
    std::size_t              bytes; // Standalone cost, including shared prop and foliage meshes.
    std::vector<EntityId>    members{};
    std::size_t              terrain_bytes = 0;
    std::vector<std::size_t> mesh_slots{};
};
struct WorldCellIndex {
    std::vector<WorldCell>       cells{};
    std::vector<std::size_t>     mesh_bytes{};
    std::unordered_set<EntityId> inactive{};
    [[nodiscard]] WorldCellSelection select(DirectX::XMFLOAT3 focus, std::size_t budget_bytes = default_world_cell_budget) const;
};
WorldCellIndex index_world_cells(EntityWorld const& graph, assets::AssetDatabase const& database,
                                 std::span<TerrainFoliageInstance const> foliage = {});
inline WorldCellIndex index_world_cells(SceneDocument const& document, assets::AssetDatabase const& database) {
    return index_world_cells(document, database, document.foliage);
}
WorldCellSelection select_world_cells(EntityWorld const& graph, assets::AssetDatabase const& database, DirectX::XMFLOAT3 focus,
                                      std::size_t budget_bytes = default_world_cell_budget);
inline WorldCellSelection select_world_cells(SceneDocument const& document, assets::AssetDatabase const& database, DirectX::XMFLOAT3 focus,
                                             std::size_t budget_bytes = default_world_cell_budget) {
    return index_world_cells(document, database).select(focus, budget_bytes);
}

bool has_terrain_anchors(EntityWorld const& graph);
void evaluate_terrain_anchors(EntityWorld& graph, assets::AssetDatabase const& database);
void set_terrain_anchor(EntityWorld& graph, assets::AssetDatabase const& database, EntityId prop, EntityId terrain);

EntityId add_terrain_region(EntityWorld& graph, assets::AssetDatabase& database, EntityId origin, int dx, int dz);
// Update neighboring edge derivatives in the same transaction as removing the placement.
void unlink_terrain_region(EntityWorld& graph, assets::AssetDatabase& database, EntityId entity);
void move_terrain_region(EntityWorld& graph, assets::AssetDatabase& database, EntityId entity, int dx, int dz);
bool same_terrain_grid(EntityWorld const& graph, EntityId a, EntityId b);
AssetEditResult edit_terrain_regions(EntityWorld& graph, assets::AssetDatabase& database, AssetEdit const& edit);
} // namespace tajs::scene
