#include "engine/renderer/indirect/probe_updates.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <tuple>

namespace tajs::renderer {
namespace {
ProbeCoordinate offset(ProbeCoordinate const coordinate, unsigned const index) {
    return {coordinate.x + static_cast<std::int32_t>(index % probe_grid_side),
            coordinate.y + static_cast<std::int32_t>((index / probe_grid_side) % probe_grid_side),
            coordinate.z + static_cast<std::int32_t>(index / (probe_grid_side * probe_grid_side))};
}

unsigned cell_distance(ProbeCoordinate const left, ProbeCoordinate const right) {
    return static_cast<unsigned>(std::max({std::abs(left.x - right.x), std::abs(left.y - right.y), std::abs(left.z - right.z)}));
}

bool finite_bounds(ProbeBounds const& bounds) {
    for (unsigned axis = 0U; axis < 3U; ++axis) {
        if (!std::isfinite(bounds.minimum[axis]) || !std::isfinite(bounds.maximum[axis]) || bounds.minimum[axis] > bounds.maximum[axis]) {
            return false;
        }
    }
    return true;
}

bool within_influence(ProbeCoordinate const coordinate, float const spacing, ProbeBounds const& bounds, double const influence) {
    std::array const point{(static_cast<double>(coordinate.x) + 0.5) * spacing, (static_cast<double>(coordinate.y) + 0.5) * spacing,
                           (static_cast<double>(coordinate.z) + 0.5) * spacing};
    for (unsigned axis = 0U; axis < 3U; ++axis) {
        double const low = static_cast<double>(bounds.minimum[axis]) - influence;
        double const high = static_cast<double>(bounds.maximum[axis]) + influence;
        // CPU doubles bracket the shader's float cell-center calculation at boundaries.
        double const margin = 4.0 * std::numeric_limits<float>::epsilon() * std::max({1.0, std::abs(low), std::abs(high)});
        if (point[axis] < low - margin || point[axis] > high + margin) {
            return false;
        }
    }
    return true;
}
} // namespace

unsigned ProbeUpdates::cell_slot(ProbeCoordinate const coordinate) {
    constexpr unsigned mask = probe_grid_side - 1U;
    static_assert((probe_grid_side & mask) == 0U);
    auto const x = static_cast<std::uint32_t>(coordinate.x) & mask;
    auto const y = static_cast<std::uint32_t>(coordinate.y) & mask;
    auto const z = static_cast<std::uint32_t>(coordinate.z) & mask;
    return (z * probe_grid_side + y) * probe_grid_side + x;
}

bool ProbeUpdates::valid_grid(std::array<float, 3> const camera, float const spacing, float const radius) {
    if (!std::isfinite(spacing) || spacing <= 0.0F || !std::isfinite(radius) || radius <= 0.0F) {
        return false;
    }
    double squared_grid_distance = 0;
    for (auto component : camera) {
        double const position = static_cast<double>(component) / spacing;
        squared_grid_distance += position * position;
        if (!std::isfinite(position) || std::abs(position) >= static_cast<double>(1U << 21U)) {
            return false;
        }
        double const first = (std::floor(position) - probe_grid_side / 2U + 0.5) * spacing;
        double const last = first + (probe_grid_side - 1U) * static_cast<double>(spacing);
        if (std::abs(first) > std::numeric_limits<float>::max() || std::abs(last) > std::numeric_limits<float>::max() ||
            (probe_grid_side - 1U) * static_cast<double>(spacing) > std::numeric_limits<float>::max()) {
            return false;
        }
    }
    return squared_grid_distance < static_cast<double>(std::uint64_t{1} << 42U);
}

bool ProbeUpdates::prepare(std::array<float, 3> const camera, float const spacing, float const radius, unsigned const budget) {
    if (!budget || !valid_grid(camera, spacing, radius)) {
        return false;
    }
    std::array<double, 3>       grid_camera{};
    std::array<std::int32_t, 3> center{};
    for (unsigned axis = 0U; axis < 3U; ++axis) {
        grid_camera[axis] = static_cast<double>(camera[axis]) / spacing;
        center[axis] = static_cast<std::int32_t>(std::floor(grid_camera[axis]));
    }
    constexpr auto        half_side = static_cast<std::int32_t>(probe_grid_side / 2U);
    ProbeCoordinate const desired{center[0] - half_side, center[1] - half_side, center[2] - half_side};
    unsigned              chosen = probe_volume_count;
    unsigned              nearest = probe_grid_side / 2U;
    for (unsigned index = 0U; index < probe_volume_count; ++index) {
        auto const&    volume = volumes_[index];
        unsigned const distance = cell_distance(volume.origin, desired);
        if (volume.initialized && volume.spacing == spacing && volume.radius == radius && distance < nearest) {
            nearest = distance;
            chosen = index;
        }
    }
    if (chosen == probe_volume_count) {
        chosen = 0U;
        for (unsigned index = 0U; index < probe_volume_count; ++index) {
            if (!volumes_[index].initialized) {
                chosen = index;
                break;
            }
            if (volumes_[index].last_used < volumes_[chosen].last_used) {
                chosen = index;
            }
        }
        volumes_[chosen] = {.origin = desired, .spacing = spacing, .radius = radius, .initialized = true};
    } else if (nearest >= 2U) {
        // The toroidal slots retain all overlapping world cells. Only entering cells
        // have mismatched stamps and need new rays.
        volumes_[chosen].origin = desired;
    }
    active_volume_ = chosen;
    auto& volume = volumes_[chosen];
    if (use_serial_ == std::numeric_limits<std::uint64_t>::max()) {
        for (auto& cached : volumes_) {
            cached.last_used = cached.initialized ? 1U : 0U;
            cached.refreshed.fill(cached.last_used);
        }
        use_serial_ = 1U;
    }
    volume.last_used = ++use_serial_;
    oldest_retained_frames_ = 0;

    struct Candidate {
        ProbeCoordinate coordinate;
        double          distance_squared;
    };
    std::array<Candidate, probe_cells_per_volume> invalid{};
    pending_count_ = 0U;
    for (unsigned index = 0U; index < probe_cells_per_volume; ++index) {
        auto const  coordinate = offset(volume.origin, index);
        auto const& stamp = volume.cells[cell_slot(coordinate)];
        if (stamp.valid != 0U && stamp.coordinate == coordinate) {
            oldest_retained_frames_ = std::max(oldest_retained_frames_, use_serial_ - volume.refreshed[cell_slot(coordinate)]);
            continue;
        }
        double const dx = coordinate.x + 0.5 - grid_camera[0];
        double const dy = coordinate.y + 0.5 - grid_camera[1];
        double const dz = coordinate.z + 0.5 - grid_camera[2];
        invalid[pending_count_++] = {coordinate, dx * dx + dy * dy + dz * dz};
    }
    auto const end = invalid.begin() + pending_count_;
    std::sort(invalid.begin(), end, [](Candidate const& left, Candidate const& right) {
        return std::tie(left.distance_squared, left.coordinate.z, left.coordinate.y, left.coordinate.x) <
               std::tie(right.distance_squared, right.coordinate.z, right.coordinate.y, right.coordinate.x);
    });
    request_count_ = std::min(budget, pending_count_);
    for (unsigned index = 0U; index < request_count_; ++index) {
        auto const coordinate = invalid[index].coordinate;
        requests_[index] = {coordinate, chosen * probe_cells_per_volume + cell_slot(coordinate)};
    }
    return true;
}

IndirectWork ProbeUpdates::work(bool geometry) const {
    IndirectWork result;
    result.probe_requests = pending_count_;
    result.probe_updates = request_count_;
    result.probe_queries = geometry ? request_count_ * probe_ray_count : 0U;
    result.retained_cells = active_volume_ < probe_volume_count ? probe_cells_per_volume - pending_count_ : 0;
    result.oldest_retained_frames = result.retained_cells ? oldest_retained_frames_ : 0;
    return result;
}

void ProbeUpdates::finish_update() {
    for (auto const& request : requests()) {
        auto& volume = volumes_[request.slot / probe_cells_per_volume];
        volume.cells[request.slot % probe_cells_per_volume] = {request.coordinate, 1U};
        volume.refreshed[request.slot % probe_cells_per_volume] = use_serial_;
    }
    request_count_ = 0U;
    recount_pending();
}

void ProbeUpdates::invalidate() {
    for (auto& volume : volumes_) {
        for (auto& stamp : volume.cells) {
            stamp.valid = 0U;
        }
    }
    request_count_ = 0U;
    recount_pending();
}

void ProbeUpdates::invalidate(std::span<ProbeBounds const> const bounds, float const shadow_range) {
    if (bounds.empty()) {
        return;
    }
    if (!std::isfinite(shadow_range) || shadow_range < 0.0F || !std::ranges::all_of(bounds, finite_bounds)) {
        invalidate();
        return;
    }
    for (auto& volume : volumes_) {
        if (!volume.initialized) {
            continue;
        }
        double const influence = static_cast<double>(volume.radius) + shadow_range;
        for (auto& stamp : volume.cells) {
            if (stamp.valid != 0U && std::ranges::any_of(bounds, [&](ProbeBounds const& bound) {
                    return within_influence(stamp.coordinate, volume.spacing, bound, influence);
                })) {
                stamp.valid = 0U;
            }
        }
    }
    request_count_ = 0U;
    recount_pending();
}

void ProbeUpdates::recount_pending() {
    pending_count_ = 0U;
    if (active_volume_ == probe_volume_count) {
        return;
    }
    auto const& volume = volumes_[active_volume_];
    for (unsigned index = 0U; index < probe_cells_per_volume; ++index) {
        auto const  coordinate = offset(volume.origin, index);
        auto const& stamp = volume.cells[cell_slot(coordinate)];
        pending_count_ += stamp.valid == 0U || stamp.coordinate != coordinate;
    }
}

ProbeCoordinate ProbeUpdates::origin() const {
    return active_volume_ == probe_volume_count ? ProbeCoordinate{} : volumes_[active_volume_].origin;
}

std::array<float, 4> ProbeUpdates::origin_spacing() const {
    if (active_volume_ == probe_volume_count) {
        return {};
    }
    auto const& volume = volumes_[active_volume_];
    return {(static_cast<float>(volume.origin.x) + 0.5F) * volume.spacing, (static_cast<float>(volume.origin.y) + 0.5F) * volume.spacing,
            (static_cast<float>(volume.origin.z) + 0.5F) * volume.spacing, volume.spacing};
}

float ProbeUpdates::radius() const { return active_volume_ == probe_volume_count ? 0.0F : volumes_[active_volume_].radius; }

std::array<ProbeStamp, probe_cell_count + 1U> ProbeUpdates::metadata() const {
    std::array<ProbeStamp, probe_cell_count + 1U> result{};
    if (active_volume_ == probe_volume_count) {
        return result;
    }
    result[0] = {origin(), active_volume_ + 1U};
    for (unsigned index = 0U; index < probe_volume_count; ++index) {
        std::copy(volumes_[index].cells.begin(), volumes_[index].cells.end(), result.begin() + 1U + index * probe_cells_per_volume);
    }
    for (auto const& request : requests()) {
        result[request.slot + 1U] = {request.coordinate, 1U};
    }
    return result;
}
} // namespace tajs::renderer
