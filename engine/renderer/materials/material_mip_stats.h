#pragma once

#include "engine/graphics/memory/gpu_memory.h"

#include <array>
#include <cstdint>

namespace tajs::renderer {
// A projected publication reports one reason per distinct product. For
// aliases prefer the last applicable reason in this list, independently
// of the order in which the contributing bindings were discovered.
enum class MaterialMipPin : std::uint8_t {
    None,
    ViewPolicy,
    CompleteTail,
    Binding,
    LinearColor,
    SrgbData,
    Hdr,
    BaseSampler,
    NoMipmaps,
    Coverage,
    Count
};

// Bytes are tight payloads, excluding D3D12 alignment. Source and product
// account for whole encoded inputs and prepared chains, even on a DDC hit.
// Transfer counters and stale completions accumulate for this view's lifetime.
// Other fields describe its latest prepare. Shared payloads can appear in
// several views and must not be summed to estimate device allocation.
struct MaterialMipStats {
    unsigned streamed = 0, pinned = 0, requests = 0, shared = 0, pending = 0, deferred = 0;
    std::array<unsigned, static_cast<unsigned>(MaterialMipPin::Count)> pin_counts{};
    unsigned                                                           stale = 0;
    // CPU work partitioning immutable meshes into UV islands this prepare.
    // A hit is one placement reusing a partition. Count each referenced
    // vertex once per build. Projection and transfers are outside the timer.
    unsigned      chart_builds = 0, chart_cache_hits = 0;
    std::uint64_t chart_vertices = 0;
    double        chart_build_ms = 0;
    std::uint64_t gpu_budget_bytes = 0, cpu_budget_bytes = 0, gpu_over_budget_bytes = 0, cpu_over_budget_bytes = 0;
    unsigned      gpu_evictions = 0, cpu_evictions = 0, cpu_reloads = 0, gpu_budget_blocked = 0;
    // Promotions that fit the view's payload target but could not secure device backing.
    unsigned                     gpu_admission_blocked = 0;
    graphics::ResidencyShortfall shortfall{};
    std::uint64_t                requested_bytes = 0;
    std::uint64_t                pinned_bytes = 0, cpu_chain_bytes = 0;
    // Independent minima across streamed products. Admission is the
    // view's own claim, including unfinished transfers. A shared product
    // may already expose finer levels in this view.
    unsigned      requested_mip = 0, merged_mip = 0, admitted_mip = 0, resident_mip = 0;
    unsigned      coarser_than_requested = 0;
    std::uint64_t source_bytes = 0, product_bytes = 0, uploaded_bytes = 0, copied_bytes = 0;
    std::uint64_t reused_bytes = 0;
    unsigned      mapped_tiles = 0;
    bool          memory_pressure = false;
    unsigned      pressure_reduced = 0;
    std::uint64_t resident_bytes = 0, pending_bytes = 0;
};
} // namespace tajs::renderer
