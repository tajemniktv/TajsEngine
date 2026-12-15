#pragma once

#include "engine/renderer/transport/ray_acceleration.h"
#include "engine/scene/ray_settings.h"

#include <optional>
#include <unordered_map>
#include <vector>

namespace tajs::renderer {
// Addressing and immutable-topology checks are shared by the CPU preparation
// queue and GPU publication. No device or renderer is needed to run them.
[[nodiscard]] bool gpu_bvh_supported(PackedRayGeometry const& atlas);
[[nodiscard]] bool gpu_bvh_can_refit(PackedRayGeometry const& previous, PackedRayGeometry const& current);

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
    std::optional<unsigned>    changed;
};

[[nodiscard]] RayPartitions ray_partitions(PackedRayGeometry const& atlas, std::optional<unsigned> slot = {});

// Immutable topology only. Each reference is either a packed leaf or a job
// index on the next level. Levels run in reverse, never polling another group.
struct CompressedPartitions {
    enum class Mode { Group, SingleLeaf, BinarySize, BinaryRange };
    struct Mesh {
        std::uint32_t source, root;
        Mode          mode;
        [[nodiscard]] bool gpu() const { return mode == Mode::Group || mode == Mode::SingleLeaf; }
    };
    struct Job {
        std::uint32_t root, destination, first, count;
    };
    std::vector<Mesh>          meshes;
    std::vector<Job>           jobs;
    std::vector<std::uint32_t> children, levels;
    unsigned                   node_count = 0, fallback_nodes = 0;

    // Compact jobs address 16-byte blocks, except for root and binary nodes
    // which retain the shared 32-byte stride. Each leaf indexes the permuted
    // triangle stream. The permutation is immutable across compatible refits.
    bool                       compact = false;
    std::vector<std::uint32_t> triangle_order;
    explicit CompressedPartitions(PackedRayGeometry const& atlas, bool compact_layout = false);
    [[nodiscard]] PackedGpuRayNodes encode_compact(PackedRayGeometry const& atlas) const;

    // Call only after checking refit lineage and identical binary links.
    [[nodiscard]] bool accepts_bounds(PackedRayGeometry const& atlas) const;
    [[nodiscard]] bool accepts_replacement(unsigned slot, RayBlas const& old_mesh, RayBlas const& replacement) const;
    struct Interval {
        unsigned first, end;
    };
    [[nodiscard]] std::vector<Interval> intervals(unsigned slot) const;
    [[nodiscard]] std::vector<RayBvhNode> fallback(PackedRayGeometry const& atlas) const;
};

// Same-order encodings only. Compact8 publication also needs a triangle permutation.
[[nodiscard]] PackedGpuRayNodes gpu_ray_nodes(PackedRayGeometry const& atlas, scene::RayTraversalMethod method);

// Inspect the uploaded layout. Single leaves and meshes that could not be
// compressed safely keep their original binary representation.
[[nodiscard]] scene::RayTraversalMethod gpu_ray_traversal(RayBvhNode const& root);
} // namespace tajs::renderer
