#pragma once

#include "engine/scene/render_world.h"

#include <filesystem>

namespace tajs::scene {
struct GlbSnapshotStats {
    std::size_t sections = 0;
    std::size_t skipped_nontriangles = 0;
    std::size_t triangles = 0;
    std::size_t images = 0;
};

// Exports evaluated triangle geometry and a metallic/roughness material
// subset to a new file. No hierarchy, simulation or live links are retained.
GlbSnapshotStats export_glb_snapshot(RenderWorldSnapshot const& world, std::filesystem::path const& destination);
} // namespace tajs::scene
