#include "tests/support/environment.h"
#include "engine/renderer/indirect/probe_updates.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace tajs::renderer;

using tajs::test::require;

unsigned valid_cells(ProbeUpdates const& updates) {
    auto const metadata = updates.metadata();
    auto const first = metadata.begin() + 1U + updates.active_volume() * probe_cells_per_volume;
    return static_cast<unsigned>(
        std::count_if(first, first + probe_cells_per_volume, [](ProbeStamp const& cell) { return cell.valid != 0U; }));
}

void converge(ProbeUpdates& updates, std::array<float, 3> const camera, float const spacing = 1.0F, float const radius = 1.0F,
              unsigned const budget = 64U) {
    unsigned iterations = 0U;
    do {
        require(updates.prepare(camera, spacing, radius, budget), "A finite camera cache must prepare.");
        require(updates.requests().size() <= budget, "Every update must obey the requested budget.");
        updates.finish_update();
        require(++iterations <= probe_cells_per_volume, "The cache must converge without unbounded retries.");
    } while (updates.pending_count() != 0U);
}

void check_slots() {
    std::set<unsigned> slots;
    for (int z = -12; z < -4; ++z) {
        for (int y = -12; y < -4; ++y) {
            for (int x = -12; x < -4; ++x) {
                auto const slot = ProbeUpdates::cell_slot({x, y, z});
                require(slot < probe_cells_per_volume, "Toroidal addresses must stay within a volume.");
                require(slots.insert(slot).second, "An eight-cell window must have no aliasing, including negative coordinates.");
                require(ProbeUpdates::cell_slot({x + 8, y - 16, z + 24}) == slot, "Toroidal addresses must repeat every eight cells.");
            }
        }
    }
    require(slots.size() == probe_cells_per_volume, "A complete neighborhood must use every physical cell.");
}

void check_batches() {
    ProbeUpdates updates;
    require(updates.pending_count() == 0U && !updates.needs_update() && updates.metadata()[0].valid == 0U,
            "An unprepared cache must have no resident data or pending GPU work.");
    require(updates.prepare({0.25F, 0.25F, 0.25F}, 1.0F, 4.0F, 17U), "Initial preparation must succeed.");
    require(updates.pending_count() == 512U && updates.requests().size() == 17U,
            "Initial work must cover the whole neighborhood in bounded batches.");
    require(valid_cells(updates) == 17U, "The GPU metadata may publish only cells updated before its consumers this frame.");
    auto const first = std::vector(updates.requests().begin(), updates.requests().end());
    auto const distance = [](ProbeCoordinate const coordinate) {
        double const x = coordinate.x + 0.25;
        double const y = coordinate.y + 0.25;
        double const z = coordinate.z + 0.25;
        return x * x + y * y + z * z;
    };
    require(std::is_sorted(first.begin(), first.end(),
                           [&](ProbeUpdate const& a, ProbeUpdate const& b) { return distance(a.coordinate) < distance(b.coordinate); }),
            "Cells closest to the camera must update first.");
    require(updates.prepare({0.25F, 0.25F, 0.25F}, 1.0F, 4.0F, 17U) && std::ranges::equal(first, updates.requests()),
            "Preparation without recording must not consume work or change the chosen cells.");
    updates.finish_update();
    require(updates.pending_count() == 495U && !updates.needs_update() && valid_cells(updates) == 17U,
            "Only finished requests become committed valid cells.");
    updates.finish_update();
    require(updates.pending_count() == 495U, "Finishing an empty batch must not fabricate more progress.");
    converge(updates, {0.25F, 0.25F, 0.25F}, 1.0F, 4.0F, 17U);
    require(valid_cells(updates) == 512U && updates.pending_count() == 0U, "All cells must eventually become valid.");
    require(updates.prepare({0.25F, 0.25F, 0.25F}, 1.0F, 4.0F, 17U) && !updates.needs_update(),
            "A completed static cache must execute no more ray updates.");
}

void check_rejected_inputs() {
    ProbeUpdates updates;
    converge(updates, {0.0F, 0.0F, 0.0F});
    auto const saved = updates.metadata();
    auto const check = [&](std::array<float, 3> const camera, float const spacing, float const radius, unsigned const budget = 64U) {
        require(!updates.prepare(camera, spacing, radius, budget), "Invalid coordinates and grid parameters must be rejected.");
        require(updates.metadata() == saved && updates.pending_count() == 0U && !updates.needs_update(),
                "Rejected preparation must preserve the last usable cache.");
    };
    constexpr float nan = std::numeric_limits<float>::quiet_NaN();
    constexpr float infinity = std::numeric_limits<float>::infinity();
    constexpr float huge = std::numeric_limits<float>::max();
    check({0, 0, 0}, 0, 1);
    check({0, 0, 0}, -1, 1);
    check({0, 0, 0}, nan, 1);
    check({0, 0, 0}, infinity, 1);
    check({0, 0, 0}, 1, 0);
    check({0, 0, 0}, 1, nan);
    check({0, 0, 0}, 1, infinity);
    check({0, 0, 0}, 1, 1, 0U);
    check({nan, 0, 0}, 1, 1);
    check({0, infinity, 0}, 1, 1);
    check({0, 0, -infinity}, 1, 1);
    check({huge, 0, 0}, 1, 1);
    check({0, 0, 0}, huge, 1);
    check({huge, 0, 0}, huge, 1);
    check({2097152.0F, 0, 0}, 1, 1);
    check({1500000.0F, 1500000.0F, 0}, 1, 1);
    require(updates.prepare({-0.01F, -0.01F, -0.01F}, 1.0F, 1.0F), "Negative camera coordinates must remain supported.");
    ProbeUpdates fresh;
    require(fresh.prepare({-0.01F, -0.01F, -0.01F}, 1.0F, 1.0F) && fresh.origin() == ProbeCoordinate{-5, -5, -5},
            "Cell coordinates must use floor rather than truncation around zero.");
}

std::uint64_t value_for(ProbeCoordinate const coordinate) {
    auto const x = static_cast<std::uint32_t>(coordinate.x);
    auto const y = static_cast<std::uint32_t>(coordinate.y);
    auto const z = static_cast<std::uint32_t>(coordinate.z);
    return (static_cast<std::uint64_t>(x) * 0x9e3779b185ebca87ULL) ^ (static_cast<std::uint64_t>(y) * 0xc2b2ae3d27d4eb4fULL) ^
           (static_cast<std::uint64_t>(z) * 0x165667b19e3779f9ULL);
}

void check_motion_and_full_equivalence() {
    ProbeUpdates                                incremental;
    std::array<std::uint64_t, probe_cell_count> atlas{};
    auto const                                  record = [](ProbeUpdates& updates, std::array<std::uint64_t, probe_cell_count>& values) {
        for (auto const& request : updates.requests()) {
            values[request.slot] = value_for(request.coordinate);
        }
        updates.finish_update();
    };
    do {
        require(incremental.prepare({0, 0, 0}, 1.0F, 1.0F, 64U), "Incremental initialization must succeed.");
        record(incremental, atlas);
    } while (incremental.pending_count() != 0U);
    auto const origin = incremental.origin();
    require(incremental.prepare({1.99F, 0, 0}, 1.0F, 1.0F, 64U) && incremental.origin() == origin && incremental.pending_count() == 0U,
            "Subthreshold movement must not jitter the grid or cause new rays.");
    require(incremental.prepare({2, 0, 0}, 1.0F, 1.0F, 64U) && incremental.origin() == ProbeCoordinate{-2, -4, -4} &&
                incremental.pending_count() == 128U && incremental.requests().size() == 64U,
            "A two-cell shift must retain six slices and refresh only the two entering slices.");
    auto const metadata = incremental.metadata();
    for (unsigned index = 1U; index <= probe_cells_per_volume; ++index) {
        auto const& stamp = metadata[index];
        if (stamp.valid != 0U && stamp.coordinate.x < 4) {
            require(atlas[index - 1U] == value_for(stamp.coordinate), "Overlapping cache payload must remain unchanged during movement.");
        }
    }
    record(incremental, atlas);
    require(incremental.pending_count() == 64U, "The entering region must finish in the expected number of bounded updates.");
    require(incremental.prepare({2, 0, 0}, 1.0F, 1.0F, 64U), "The remaining moving-grid batch must prepare.");
    record(incremental, atlas);

    ProbeUpdates                                full;
    std::array<std::uint64_t, probe_cell_count> full_atlas{};
    require(full.prepare({2, 0, 0}, 1.0F, 1.0F, 512U), "The reference full update must prepare.");
    record(full, full_atlas);
    require(incremental.metadata() == full.metadata() && atlas == full_atlas,
            "Incremental rolling updates must converge to the same cell stamps and payload as a full rebuild.");
    require(incremental.pending_count() == 0U, "Rolling convergence must report completion.");
}

void check_neighborhood_reuse() {
    ProbeUpdates updates;
    converge(updates, {0, 0, 0});
    unsigned const first = updates.active_volume();
    converge(updates, {100, 0, 0});
    require(updates.active_volume() != first, "A distant view must use the second neighborhood.");
    require(updates.prepare({0, 0, 0}, 1.0F, 1.0F) && updates.active_volume() == first && !updates.needs_update(),
            "Returning to the retained first neighborhood must reuse its completed cache.");
    converge(updates, {200, 0, 0});
    require(updates.active_volume() != first, "A third distant view must evict the least recently used neighborhood.");
    require(updates.prepare({0, 0, 0}, 1.0F, 1.0F) && !updates.needs_update(), "The recently used neighborhood must survive eviction.");
    require(updates.prepare({100, 0, 0}, 1.0F, 1.0F) && updates.pending_count() == 512U,
            "Returning to an evicted neighborhood must not accept the other location's stale toroidal cells.");
    updates.invalidate();
    updates.finish_update();
    require(updates.pending_count() == 512U, "Invalidation must cancel an unrecorded batch.");
    require(updates.prepare({0, 0, 0}, 1.0F, 1.0F) && updates.pending_count() == 512U,
            "Scene invalidation must clear every retained neighborhood, including inactive ones.");
}

void check_local_invalidation() {
    ProbeUpdates updates;
    converge(updates, {0, 0, 0}, 1.0F, 0.5F);
    converge(updates, {100, 0, 0}, 1.0F, 0.5F);
    std::array const changed{ProbeBounds{{0.5F, 0.5F, 0.5F}, {0.5F, 0.5F, 0.5F}}};
    updates.invalidate(changed, 0.0F);
    require(updates.pending_count() == 0U, "A bounded edit must preserve a distant active neighborhood.");
    require(updates.prepare({0, 0, 0}, 1.0F, 0.5F) && updates.pending_count() == 1U &&
                updates.requests()[0].coordinate == ProbeCoordinate{0, 0, 0},
            "A changed point must invalidate cells within its trace distance in the inactive cache too.");
    updates.finish_update();
    updates.invalidate(changed, 0.5F);
    require(updates.pending_count() == 27U, "Finite shadow influence must conservatively include boundary cells beyond the probe radius.");
    converge(updates, {0, 0, 0}, 1.0F, 0.5F);
    updates.invalidate(changed, std::numeric_limits<float>::infinity());
    require(updates.pending_count() == 512U, "An unbounded shadow influence requires a full reset.");
    converge(updates, {0, 0, 0}, 1.0F, 0.5F);
    std::array const malformed{ProbeBounds{{1, 0, 0}, {-1, 0, 0}}};
    updates.invalidate(malformed, 0.0F);
    require(updates.pending_count() == 512U, "Unknown or malformed dirty bounds must not preserve potentially stale lighting.");
}

void check_configuration_and_cancelled_batches() {
    ProbeUpdates updates;
    converge(updates, {0, 0, 0});
    require(updates.prepare({0, 0, 0}, 2.0F, 1.0F, 512U) && updates.pending_count() == 512U,
            "Changing spacing must not reuse irradiance sampled at different world positions.");
    updates.finish_update();
    require(updates.prepare({0, 0, 0}, 2.0F, 2.0F, 512U) && updates.pending_count() == 512U,
            "Changing ray distance must invalidate that neighborhood's irradiance and visibility values.");
    updates.finish_update();
    ProbeUpdates cancelled;
    require(cancelled.prepare({0, 0, 0}, 1.0F, 1.0F, 1U), "A cancellable initial batch must prepare.");
    require(cancelled.prepare({100, 0, 0}, 1.0F, 1.0F, 1U), "A new view may replace unrecorded work.");
    cancelled.finish_update();
    require(cancelled.prepare({0, 0, 0}, 1.0F, 1.0F, 1U) && cancelled.pending_count() == 512U,
            "Finishing replacement work must not validate the cancelled neighborhood's batch.");
}
} // namespace

TEST(RendererProbeUpdates, Slots) { check_slots(); }

TEST(RendererProbeUpdates, Batches) { check_batches(); }

TEST(RendererProbeUpdates, RejectedInputs) { check_rejected_inputs(); }

TEST(RendererProbeUpdates, MotionAndFullEquivalence) { check_motion_and_full_equivalence(); }

TEST(RendererProbeUpdates, NeighborhoodReuse) { check_neighborhood_reuse(); }

TEST(RendererProbeUpdates, LocalInvalidation) { check_local_invalidation(); }

TEST(RendererProbeUpdates, ConfigurationAndCancelledBatches) { check_configuration_and_cancelled_batches(); }
