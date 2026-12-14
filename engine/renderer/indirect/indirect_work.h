#pragma once

#include "engine/scene/render_settings.h"

#include <algorithm>
#include <cstdint>
#include <optional>

namespace tajs::renderer {
// One primary intersection per probe direction or software reflection sample.
// Direct visibility at the hit is separate work.
inline constexpr unsigned probe_ray_count = scene::rays_per_probe_update;

struct IndirectWork {
    unsigned      probe_requests = 0;
    unsigned      probe_updates = 0;
    unsigned      probe_queries = 0;
    unsigned      retained_cells = 0;
    std::uint64_t oldest_retained_frames = 0;
    unsigned      reflection_pixels = 0;
    unsigned      reflection_slots = 0;
    unsigned      reflection_first = 0;
    unsigned      reflection_retained = 0;
    unsigned      oldest_reflection_frames = 0;
    bool          accumulates_reflections = false;
    bool          redistributes_reflections = false;
    unsigned      protected_parity = 0;
    // Exact eligible and issued counts require an instrumented completed pass.
    std::optional<unsigned> reflection_requests;
    std::optional<unsigned> reflection_queries;
};

[[nodiscard]] constexpr unsigned probe_allowance(unsigned configured, unsigned rays, bool compete) {
    if (!rays) {
        return configured;
    }
    auto const capacity = rays / probe_ray_count;
    return std::min(configured, compete && capacity ? std::max(1U, capacity / 2U) : capacity);
}

// Assign every unused probe slot to reflection candidates. Rotating contiguous
// intervals over a bijective permutation of the viewport cap the work exactly
// without per-pixel atomics. Advancing by the issued allowance (rather than a
// frame number) also covers every pixel when probe pressure changes.
inline void allocate_reflection_slots(IndirectWork& work, unsigned budget, unsigned pixels, unsigned cursor, bool adaptive = false,
                                      unsigned protected_parity = 0U) {
    work.reflection_pixels = pixels;
    work.reflection_first = pixels ? cursor % pixels : 0U;
    work.reflection_slots = budget ? std::min(pixels, budget - std::min(budget, work.probe_queries)) : pixels;
    work.redistributes_reflections = adaptive && work.reflection_slots && work.reflection_slots < pixels;
    work.protected_parity = protected_parity;
}

// Toggle the guaranteed rank cohort once per complete sweep, even with varying
// probe pressure. The shader flips parity for the wrapped tail within a frame.
// Each continuously eligible rank keeps at least one of two consecutive turns.
[[nodiscard]] constexpr unsigned next_reflection_parity(IndirectWork const& work) {
    return work.protected_parity ^
           unsigned(work.reflection_pixels && work.reflection_first + work.reflection_slots >= work.reflection_pixels);
}

[[nodiscard]] constexpr unsigned next_reflection_slot(IndirectWork const& work) {
    return work.reflection_pixels ? (work.reflection_first + work.reflection_slots) % work.reflection_pixels : 0U;
}
} // namespace tajs::renderer
