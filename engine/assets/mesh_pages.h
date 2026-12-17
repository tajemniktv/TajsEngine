#pragma once

#include "engine/assets/mesh_detail.h"

namespace tajs::assets {
struct MeshPageReduction {
    std::vector<unsigned> indices;
    unsigned              vertex_count = 0;
    float                 error_m = 0;
};

struct MeshPage {
    MeshCluster bounds;
    // Local group indices end at the page root. Its external parent, if any,
    // addresses MeshPageHierarchy::ancestors.
    std::vector<GeometryGroup> groups;
    unsigned                   parent = ~0U;
    // Extra payload on the first page, after sharing vertices with each cut.
    unsigned ancestor_indices = 0, fine_extra_vertices = 0, pinned_extra_vertices = 0;
    // Level zero is the exact partition. Each reduction is derived directly
    // from it and shares its locked boundary. The last level is always pinned.
    std::vector<MeshPageReduction> reductions;

    [[nodiscard]] std::uint8_t fallback_level() const { return static_cast<std::uint8_t>(reductions.size()); }
    [[nodiscard]] float error(unsigned level) const { return level ? reductions.at(level - 1).error_m : 0.F; }
    [[nodiscard]] std::size_t bytes(unsigned level) const {
        if (!level) {
            return (bounds.vertex_count + fine_extra_vertices) * sizeof(MeshVertex) +
                   (bounds.index_count + ancestor_indices) * sizeof(unsigned);
        }
        auto const& reduced = reductions.at(level - 1);
        return (reduced.vertex_count + pinned_extra_vertices) * sizeof(MeshVertex) +
               (reduced.indices.size() + ancestor_indices) * sizeof(unsigned);
    }
};

struct MeshPageHierarchy {
    std::shared_ptr<MeshAsset const> source;
    std::vector<unsigned>            fine_indices;
    // One authored face per exact triangle, even for coincident faces.
    // A reduced face has no implied one-to-one source correspondence.
    std::vector<unsigned> source_triangles;
    std::vector<MeshPage> pages;
    // Coarser replacements spanning pages, in child-before-parent order.
    // Index ranges address ancestor_indices using the same source vertices.
    std::vector<GeometryGroup> ancestors;
    std::vector<unsigned>      ancestor_indices;
};

// Split a cooked forest into independently fundable subtrees. An empty
// partition signals that the placement budget requires the source mesh.
MeshPageHierarchy partition_virtual_geometry(std::shared_ptr<MeshAsset const> const& source, VirtualGeometry const& cooked,
                                             std::size_t page_limit);

// Each page has a conservative always-available fallback. Topology on
// page borders is fixed across all levels, so pages change independently.
MeshPageHierarchy build_mesh_pages(std::shared_ptr<MeshAsset const> source);
std::shared_ptr<MeshAsset const> compact_mesh_page(MeshPageHierarchy const& hierarchy, std::size_t group, std::uint8_t level);
std::shared_ptr<MeshAsset const> assemble_mesh_pages(MeshPageHierarchy const& hierarchy, std::span<std::uint8_t const> levels);
} // namespace tajs::assets
