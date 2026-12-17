#pragma once

#include "engine/scene/render_world.h"

#include <array>
#include <string_view>

namespace tajs::scene {
inline constexpr std::array<std::string_view, 10> geometry_fixture_names{"geo-cube",    "geo-sphere",   "geo-grid",   "geo-corridor",
                                                                         "geo-overlap", "geo-mirrored", "geo-relief", "geo-masked",
                                                                         "geo-cutout",  "geo-seam"};

// Count selects grid instances, corridor bays or overlap layers. Zero
// selects the canonical workload. Each placement owns a stable surface ID.
[[nodiscard]] RenderWorldSnapshot geometry_fixture(std::string_view name, unsigned count = 0);
} // namespace tajs::scene
