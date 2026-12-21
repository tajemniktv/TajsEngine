#pragma once

#include <algorithm>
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

// Logical payload bytes per atlas. Heap allocations, shader tables
// and TLAS/instance changes are accounted separately by the graphics tracker.
struct RayAtlasUpdateStats {
    RayAtlasAction action = RayAtlasAction::None;
    RayAtlasReason reason = RayAtlasReason::None;
    std::size_t    upload_bytes = 0, gpu_copy_bytes = 0, capacity_bytes = 0, overlap_bytes = 0, retained_bytes = 0;
    std::size_t    cpu_triangle_upload_bytes = 0;
    std::size_t    indexed_triangles = 0;
    unsigned       jobs = 0;
};
// Accumulate accepted publications between recorded frames, including
// asynchronous completions and multiple edits before one draw.
struct FrameGeometryUpdates {
    unsigned    publications = 0, repacks = 0;
    std::size_t upload_bytes = 0, gpu_copy_bytes = 0, peak_overlap_bytes = 0;
    std::size_t peak_cpu_triangle_upload_bytes = 0;
    // One publication can replace both atlases. Count their work separately
    // and report the peak combined logical overlap per accepted publication.
    void accept(RayAtlasUpdateStats const& primary, RayAtlasUpdateStats const& pose = {}) {
        ++publications;
        repacks += unsigned(primary.action == RayAtlasAction::Repack) + unsigned(pose.action == RayAtlasAction::Repack);
        upload_bytes += primary.upload_bytes + pose.upload_bytes;
        gpu_copy_bytes += primary.gpu_copy_bytes + pose.gpu_copy_bytes;
        // Each atlas releases its preparation buffers before preparing the
        // next. This tracks accepted work, not the global worker backlog.
        peak_cpu_triangle_upload_bytes =
            std::max({peak_cpu_triangle_upload_bytes, primary.cpu_triangle_upload_bytes, pose.cpu_triangle_upload_bytes});
        auto const overlap = primary.overlap_bytes + pose.overlap_bytes;
        if (overlap > peak_overlap_bytes)
            peak_overlap_bytes = overlap;
    }
};
} // namespace tajs::renderer
