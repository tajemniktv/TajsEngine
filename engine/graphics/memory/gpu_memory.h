#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace tajs::graphics {
enum class MemorySubsystem : std::size_t {
    General,
    Upload,
    Readback,
    Presentation,
    UserInterface,
    Geometry,
    Materials,
    Scene,
    RayTracing,
    FrameTargets,
    Visibility,
    Shadows,
    IndirectLighting,
    Reconstruction,
    Diagnostics,
    MeshPages,
    Count,
};

inline constexpr std::array<std::string_view, static_cast<std::size_t>(MemorySubsystem::Count)> memory_subsystem_names{
    "General",           "Upload staging", "Readback",    "Presentation",  "UI",         "Geometry",
    "Materials",         "Scene",          "Ray tracing", "Frame targets", "Visibility", "Shadows",
    "Indirect lighting", "Reconstruction", "Diagnostics", "Mesh pages",
};

struct ResourceMemoryStats {
    std::uint64_t live_allocations = 0;
    std::uint64_t allocation_count = 0;
    std::uint64_t allocated_bytes = 0;
    std::uint64_t peak_allocated_bytes = 0;
    // Subset of allocated_bytes held by explicit deferred-release queue entries.
    std::uint64_t pending_retirement_bytes = 0;
    // Lifetime registration or the D3D12 allocation-size query failed.
    std::uint64_t unmeasured_allocations = 0;
};

struct VideoMemoryBudget {
    std::uint64_t budget_bytes;
    std::uint64_t usage_bytes;
    std::uint64_t available_for_reservation_bytes;
    std::uint64_t reserved_bytes;
};

struct VideoMemorySample {
    VideoMemoryBudget current;
    // Maximum among available DXGI samples for this segment since device creation.
    std::uint64_t peak_usage_bytes;

    [[nodiscard]] std::uint64_t headroom_bytes() const {
        return current.usage_bytes < current.budget_bytes ? current.budget_bytes - current.usage_bytes : 0U;
    }
};

enum class AdmissionResult { None, Preferred, Reduced, Unmeasured, Deferred, Impossible, AllocationFailed, SubsystemLimit };

// When multiple requests fail, retain the widest scope that can help.
enum class ResidencyShortfall { None, Subsystem, Device };
constexpr ResidencyShortfall residency_shortfall(AdmissionResult result) {
    if (result == AdmissionResult::Deferred)
        return ResidencyShortfall::Device;
    if (result == AdmissionResult::SubsystemLimit)
        return ResidencyShortfall::Subsystem;
    return ResidencyShortfall::None;
}

constexpr std::string_view admission_name(AdmissionResult result) {
    switch (result) {
        case AdmissionResult::None:
            return "none";
        case AdmissionResult::Preferred:
            return "preferred";
        case AdmissionResult::Reduced:
            return "reduced";
        case AdmissionResult::Unmeasured:
            return "budget_unknown";
        case AdmissionResult::Deferred:
            return "insufficient_headroom";
        case AdmissionResult::SubsystemLimit:
            return "subsystem_limit";
        case AdmissionResult::Impossible:
            return "exceeds_limit";
        case AdmissionResult::AllocationFailed:
            return "allocation_failed";
    }
    return "unknown";
}

struct AdmissionStats {
    AdmissionResult last = AdmissionResult::None;
    std::uint64_t   requested_bytes = 0;
    std::uint64_t   charged_bytes = 0;
    std::uint64_t   reserved_growth_bytes = 0;
    std::uint64_t   peak_requested_bytes = 0;
    std::uint64_t   peak_growth_bytes = 0;
    std::uint64_t   reuses = 0;
    std::uint64_t   reductions = 0;
    std::uint64_t   denials = 0;
};

struct StreamingMemoryStats {
    // Live optional material and mesh-page ranges, including submitted readers.
    std::uint64_t limit_bytes = UINT64_MAX;
    std::uint64_t allocated_bytes = 0;
    std::uint64_t peak_allocated_bytes = 0;
    std::uint64_t pending_retirement_bytes = 0;
    std::uint64_t denials = 0;
    // Subset of denials that can fit after other streaming ranges retire.
    std::uint64_t deferred = 0;
};

struct ResidencyBudget {
    std::uint64_t soft_bytes = 0;
    std::uint64_t hard_bytes = UINT64_MAX;
    unsigned      priority = 0;
    bool operator==(ResidencyBudget const&) const = default;
};

struct ResidencyPolicy {
    // Physical managed heap capacity, including pool slack. Domain limits
    // apply to live ranges within the heaps, not a share of pool slack.
    std::uint64_t                                              backing_limit_bytes = UINT64_MAX;
    std::array<ResidencyBudget, memory_subsystem_names.size()> budgets{};
    bool operator==(ResidencyPolicy const&) const = default;
};

struct ResidencyStats {
    ResidencyPolicy                                          policy;
    std::uint64_t                                            peak_backing_bytes = 0;
    std::uint64_t                                            denials = 0;
    std::array<std::uint64_t, memory_subsystem_names.size()> denied{};
};

struct GpuMemorySnapshot {
    ResidencyStats       residency;
    AdmissionStats       admission;
    StreamingMemoryStats streaming;
    // Dedicated allocations plus pooled heap capacity, including unused space.
    std::uint64_t backing_bytes = 0;
    std::uint64_t block_count = 0;
    // Live resource ranges, including queued releases.
    // DXGI presentation buffers, descriptor heaps, vendor SDK and driver allocations are outside this ledger.
    ResourceMemoryStats                                            total;
    std::array<ResourceMemoryStats, memory_subsystem_names.size()> subsystems;
    // DXGI process usage and budget for adapter node 0. Residency cannot be attributed per resource.
    std::optional<VideoMemorySample> local;
    std::optional<VideoMemorySample> nonlocal;

    [[nodiscard]] ResourceMemoryStats const& subsystem(MemorySubsystem group) const { return subsystems[static_cast<std::size_t>(group)]; }
};
} // namespace tajs::graphics
