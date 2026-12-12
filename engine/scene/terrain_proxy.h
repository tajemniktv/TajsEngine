#pragma once

#include "engine/scene/render_world.h"
#include "engine/scene/world_cells.h"

#include <unordered_map>

namespace tajs::scene {
// A region has one material slot and one transform. Its chunk meshes share
// local coordinates, including the authored boundary vertices and cutouts.
struct TerrainProxySource {
    Bounds                   bounds{};
    std::vector<std::size_t> sections{}; // Indices into render_cell_sections, in primitive order.
    std::size_t              vertices = 0;
    std::size_t              indices = 0;
    float                    maximum_error_m = 0;
    [[nodiscard]] std::size_t bytes() const;
};

using TerrainProxyIndex = std::unordered_map<EntityId, TerrainProxySource>;

TerrainProxyIndex index_terrain_proxies(WorldCellIndex const& cells, std::span<EvaluatedStaticMeshSection const> sections);
EvaluatedStaticMeshSection build_terrain_proxy(TerrainProxySource const& source, std::span<EvaluatedStaticMeshSection const> sections);
} // namespace tajs::scene
