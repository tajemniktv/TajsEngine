#pragma once

#include "engine/renderer/indirect/indirect_work.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <type_traits>

namespace tajs::renderer {
inline constexpr unsigned probe_grid_side = 8U;
inline constexpr unsigned probe_cells_per_volume = probe_grid_side * probe_grid_side * probe_grid_side;
inline constexpr unsigned probe_volume_count = 2U;
inline constexpr unsigned probe_cell_count = probe_cells_per_volume * probe_volume_count;
inline constexpr unsigned probe_atlas_width = probe_grid_side * probe_grid_side;
inline constexpr unsigned probe_atlas_height = probe_grid_side * probe_volume_count * 6U;

struct ProbeCoordinate {
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::int32_t z = 0;
    bool operator==(ProbeCoordinate const&) const = default;
};

struct ProbeStamp {
    ProbeCoordinate coordinate;
    std::uint32_t   valid = 0;
    bool operator==(ProbeStamp const&) const = default;
};

struct ProbeUpdate {
    ProbeCoordinate coordinate;
    std::uint32_t   slot = 0;
    bool operator==(ProbeUpdate const&) const = default;
};

static_assert(std::is_trivially_copyable_v<ProbeStamp> && std::is_standard_layout_v<ProbeStamp>);
static_assert(std::is_trivially_copyable_v<ProbeUpdate> && std::is_standard_layout_v<ProbeUpdate>);
static_assert(sizeof(ProbeStamp) == 16U && offsetof(ProbeStamp, valid) == 12U);
static_assert(sizeof(ProbeUpdate) == 16U && offsetof(ProbeUpdate, slot) == 12U);

struct ProbeBounds {
    std::array<float, 3> minimum{};
    std::array<float, 3> maximum{};
};

// CPU scheduling is independent of graphics. A batch becomes resident only after its
// update commands have been recorded; repeated prepare calls do not fabricate progress.
class ProbeUpdates {
public:
    [[nodiscard]] static bool valid_grid(std::array<float, 3> camera, float spacing, float radius);
    [[nodiscard]] bool prepare(std::array<float, 3> camera, float spacing, float radius, unsigned budget = 64U);
    void finish_update();
    void invalidate();
    // Bounds describe changed surfaces before and after publication. A finite shadow
    // range extends their influence beyond the probe's own tracing distance.
    void invalidate(std::span<ProbeBounds const> bounds, float shadow_range);

    [[nodiscard]] std::span<ProbeUpdate const> requests() const { return std::span(requests_).first(request_count_); }
    [[nodiscard]] unsigned pending_count() const { return pending_count_; }
    [[nodiscard]] IndirectWork work(bool geometry) const;
    [[nodiscard]] bool needs_update() const { return request_count_ != 0U; }
    [[nodiscard]] unsigned active_volume() const { return active_volume_; }
    [[nodiscard]] ProbeCoordinate origin() const;
    [[nodiscard]] std::array<float, 4> origin_spacing() const;
    [[nodiscard]] float radius() const;

    // Element zero is the active origin and volume+1. Remaining elements are cell
    // stamps, including this frame's scheduled writes for subsequent GPU consumers.
    [[nodiscard]] std::array<ProbeStamp, probe_cell_count + 1U> metadata() const;
    [[nodiscard]] static unsigned cell_slot(ProbeCoordinate coordinate);

private:
    struct Volume {
        std::array<ProbeStamp, probe_cells_per_volume>    cells{};
        std::array<std::uint64_t, probe_cells_per_volume> refreshed{};
        ProbeCoordinate                                   origin;
        float                                             spacing = 0;
        float                                             radius = 0;
        std::uint64_t                                     last_used = 0;
        bool                                              initialized = false;
    };

    void recount_pending();

    std::array<Volume, probe_volume_count>          volumes_{};
    std::array<ProbeUpdate, probe_cells_per_volume> requests_{};
    unsigned                                        active_volume_ = probe_volume_count;
    unsigned                                        request_count_ = 0;
    unsigned                                        pending_count_ = 0;
    std::uint64_t                                   use_serial_ = 0;
    std::uint64_t                                   oldest_retained_frames_ = 0;
};
} // namespace tajs::renderer
