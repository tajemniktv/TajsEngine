#pragma once

#include "engine/assets/mesh_detail.h"

#include <cmath>
#include <limits>
#include <stdexcept>

namespace tajs::renderer {
// Resident indexed trial. The caller pins a projection and a uniform instance
// scale for the publication. Camera position and rotation remain GPU inputs.
// A residency mask lets tests inject unavailable replacements independently
// of I/O. The entire allocation stays alive for the lifetime of the draw.
inline assets::ClusteredMesh resident_geometry(assets::VirtualGeometry const& geometry, float pixels_per_unit, float error_pixels,
                                               std::span<unsigned char const> resident = {}) {
    auto const& groups = geometry.groups;
    if (!geometry.mesh || groups.empty() || (!resident.empty() && resident.size() != groups.size()) || !std::isfinite(pixels_per_unit) ||
        pixels_per_unit <= 0 || !std::isfinite(error_pixels) || error_pixels < 0)
        throw std::invalid_argument("Invalid resident hierarchy.");
    assets::ClusteredMesh result{geometry.mesh, {}};
    auto&                 clusters = result.clusters;
    clusters.reserve(groups.size());
    std::vector<bool> blocked(groups.size());
    for (unsigned i = 0; i < groups.size(); ++i) {
        auto const& g = groups[i];
        if (g.parent != ~0U && (g.parent <= i || g.parent >= groups.size()))
            throw std::invalid_argument("Invalid replacement order.");
        if (!resident.empty() && !resident[i]) {
            if (g.parent == ~0U)
                throw std::invalid_argument("Missing resident root.");
            blocked[g.parent] = true;
        }
        auto const threshold = g.error_m == 0 || blocked[i] ? 0.F
                               : error_pixels == 0          ? std::numeric_limits<float>::max()
                                                            : g.error_m * pixels_per_unit / error_pixels;
        clusters.push_back({g.min, g.max, g.first_index, g.index_count, 0, g.parent, threshold});
    }
    // A blocked parent becomes a terminal group. Hide all descendants, even
    // resident grandchildren, so an unavailable sibling never creates a hole.
    for (auto i = groups.size(); i-- > 0;) {
        auto const parent = groups[i].parent;
        if (parent != ~0U && blocked[parent]) {
            blocked[i] = true;
            clusters[i].refine_below_w = -1.F;
        }
    }
    return result;
}
} // namespace tajs::renderer
