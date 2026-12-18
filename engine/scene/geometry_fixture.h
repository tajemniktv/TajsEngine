#pragma once

#include "engine/scene/render_world.h"

#include <array>
#include <string_view>

namespace tajs::scene {
inline constexpr std::array<std::string_view, 21> geometry_fixture_names{
    "geo-cube",     "geo-sphere",  "geo-grid",   "geo-corridor", "geo-overlap",  "geo-mirrored", "geo-relief",
    "geo-masked",   "geo-cutout",  "geo-seam",   "geo-deform",   "geo-rigid",    "geo-morph",    "geo-skin",
    "geo-occluded", "geo-partial", "geo-column", "geo-plane",    "geo-cylinder", "geo-cone",     "geo-capsule"};
[[nodiscard]] constexpr bool animated_geometry_fixture(std::string_view name) {
    return name == "geo-deform" || name == "geo-rigid" || name == "geo-morph" || name == "geo-skin";
}

// Count selects grid instances, corridor bays or overlap layers. Zero
// selects the canonical workload. Each placement owns a stable surface ID.
[[nodiscard]] RenderWorldSnapshot geometry_fixture(std::string_view name, unsigned count = 0);
// Absolute pose of an animated geometry fixture. Preserve the last published snapshot between
// calls so the renderer can match corresponding vertices across motion.
inline constexpr unsigned geometry_pose_period = 64;
void pose_geometry_fixture(RenderWorldSnapshot& world, unsigned step);
} // namespace tajs::scene
