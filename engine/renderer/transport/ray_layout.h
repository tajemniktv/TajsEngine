#pragma once

#include "engine/renderer/transport/ray_acceleration.h"
#include "engine/scene/ray_settings.h"

#include <unordered_map>
#include <vector>

namespace tajs::renderer {
struct PackedGpuRayNodes {
    std::vector<RayBvhNode> nodes;
    // Original atlas root to compact GPU root, including binary fallbacks.
    std::unordered_map<std::uint32_t, std::uint32_t> roots;
};

// Only node offsets change. Triangle indices remain absolute in the CPU atlas.
[[nodiscard]] PackedGpuRayNodes gpu_ray_nodes(PackedRayGeometry const& atlas, scene::RayTraversalMethod method);

// Inspect the uploaded layout. Single leaves and meshes that could not be
// compressed safely keep their original binary representation.
[[nodiscard]] scene::RayTraversalMethod gpu_ray_traversal(RayBvhNode const& root);
} // namespace tajs::renderer
