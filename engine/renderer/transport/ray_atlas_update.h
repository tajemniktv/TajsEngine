#pragma once

#include <cstddef>
#include <string_view>

namespace tajs::renderer {
enum class RayAtlasAction { None, Reuse, Range, Repack };
enum class RayAtlasReason { None, Initial, Forced, Animated, Builder, Membership, Capacity, Topology, Payload, Fragmentation };

constexpr std::string_view ray_atlas_action_name(RayAtlasAction action) {
    switch (action) {
        case RayAtlasAction::None:
            return "none";
        case RayAtlasAction::Reuse:
            return "reuse";
        case RayAtlasAction::Range:
            return "range";
        case RayAtlasAction::Repack:
            return "repack";
    }
    return "unknown";
}

constexpr std::string_view ray_atlas_reason_name(RayAtlasReason reason) {
    switch (reason) {
        case RayAtlasReason::None:
            return "none";
        case RayAtlasReason::Initial:
            return "initial";
        case RayAtlasReason::Forced:
            return "forced";
        case RayAtlasReason::Animated:
            return "animated";
        case RayAtlasReason::Builder:
            return "builder";
        case RayAtlasReason::Membership:
            return "membership";
        case RayAtlasReason::Capacity:
            return "capacity";
        case RayAtlasReason::Topology:
            return "topology";
        case RayAtlasReason::Payload:
            return "payload";
        case RayAtlasReason::Fragmentation:
            return "fragmentation";
    }
    return "unknown";
}

// Logical payload bytes for the primary atlas. Heap allocations, shader tables
// and TLAS/instance changes are accounted separately by the graphics tracker.
struct RayAtlasUpdateStats {
    RayAtlasAction action = RayAtlasAction::None;
    RayAtlasReason reason = RayAtlasReason::None;
    std::size_t    upload_bytes = 0, gpu_copy_bytes = 0, capacity_bytes = 0, overlap_bytes = 0, retained_bytes = 0;
    unsigned       jobs = 0;
};
} // namespace tajs::renderer
