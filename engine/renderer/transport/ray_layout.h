#pragma once

#include "engine/renderer/transport/ray_acceleration.h"
#include "engine/scene/ray_settings.h"

#include <vector>

namespace tajs::renderer {
// Convert only the GPU node stream. Mesh roots and triangle indices retain
// their absolute offsets in the original binary atlas.
[[nodiscard]] std::vector<RayBvhNode> gpu_ray_nodes(PackedRayGeometry const& atlas, scene::RayTraversalMethod method);
} // namespace tajs::renderer
