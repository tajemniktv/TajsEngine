#pragma once

#include "engine/renderer/emitters/mesh_lights.h"

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace tajs::renderer {
using PathWord = std::array<std::uint32_t, 4>;

struct PathMediaTables {
    bool grids = false;
    bool spectra = false;

    [[nodiscard]] bool covers(PathMediaTables wanted) const { return (!wanted.grids || grids) && (!wanted.spectra || spectra); }
};

// One structured SRV keeps bounded devices within the Tier 1 descriptor limit.
// The header points to 3-word emissive triangles. When grids are present it
// is followed by per-instance field pointers, transforms and shared voxel data.
std::vector<PathWord> build_path_data(std::span<scene::EvaluatedStaticMeshSection const> sections, std::span<MeshLight const> lights,
                                      PathMediaTables media);
} // namespace tajs::renderer
