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

// Each word describes a contiguous leaf and the depth of the split to
// its right. A deeper subtree occupies a single slot in the parent job.
// The GPU derives bounds and both child links, without uploading CPU nodes.
struct RayPartitions {
    struct Job {
        std::uint32_t first, count, root, base, root_split;
    };
    std::vector<std::uint32_t> words;
    std::vector<Job>           jobs;
    std::vector<unsigned>      levels;
};

[[nodiscard]] RayPartitions ray_partitions(PackedRayGeometry const& atlas);

// Only node offsets change. Triangle indices remain absolute in the CPU atlas.
[[nodiscard]] PackedGpuRayNodes gpu_ray_nodes(PackedRayGeometry const& atlas, scene::RayTraversalMethod method);

// Inspect the uploaded layout. Single leaves and meshes that could not be
// compressed safely keep their original binary representation.
[[nodiscard]] scene::RayTraversalMethod gpu_ray_traversal(RayBvhNode const& root);
} // namespace tajs::renderer
