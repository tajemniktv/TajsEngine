#pragma once

#include "engine/assets/mesh_detail.h"

namespace tajs::assets {
struct MeshPage {
    MeshCluster           bounds;
    std::vector<unsigned> fallback_indices;
    float                 error_m = 0;

    [[nodiscard]] std::size_t fine_bytes() const {
        return bounds.vertex_count * sizeof(MeshVertex) + bounds.index_count * sizeof(unsigned);
    }
};

struct MeshPageHierarchy {
    std::shared_ptr<MeshAsset const> source;
    std::vector<unsigned>            fine_indices;
    std::vector<MeshPage>            pages;
};

// Each page has a conservative always-available fallback. Topology on
// page borders is fixed at both resolutions, so pages change independently.
MeshPageHierarchy build_mesh_pages(std::shared_ptr<MeshAsset const> source);
std::shared_ptr<MeshAsset const> assemble_mesh_pages(MeshPageHierarchy const& hierarchy, std::span<std::uint8_t const> fine);
} // namespace tajs::assets
