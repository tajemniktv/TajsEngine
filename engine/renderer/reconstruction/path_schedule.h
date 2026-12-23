#pragma once

#include "engine/renderer/frame/frame_options.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace tajs::renderer {
// Full-resolution coordinates are (x, y) + stride * local pixel.
// The first batch refines a full-view preview. Subsequent batches trace
// contiguous rectangles in the unpublished history slot.
struct PathPhase {
    unsigned      samples = 0;
    unsigned      stride = 1;
    unsigned      index = 0;
    unsigned      count = 1;
    unsigned      x = 0, y = 0;
    unsigned      width = 0, height = 0;
    unsigned      bounce_budget = 0;
    unsigned      controller_slots = 0, light_slots = 0, work_per_path = 0;
    std::uint64_t timing_generation = 0, timing_frame = 0;

    [[nodiscard]] bool refines_preview() const { return stride > 1U; }
    [[nodiscard]] unsigned completed_samples() const { return index + 1U == count ? samples : 0U; }
    [[nodiscard]] std::uint64_t pixel_samples() const { return std::uint64_t{width} * height * samples; }
};

// Measured Reference pass work from a completed submission on this view.
struct PathPhaseTiming {
    std::uint64_t generation = 0, frame = 0, slots = 0;
    double        milliseconds = 0;
};

class PathSchedule {
public:
    // The target is advisory. Neither a cheap measurement nor a slow frame
    // may remove the hard work ceiling or reduce progress to zero.
    static constexpr unsigned bounce_slots = scene::RenderSettings::max_path_slots;
    static constexpr unsigned minimum_slots = scene::RenderSettings::min_path_slots;

    void reset() {
        samples_ = 0;
        cancel_partial();
        reset_timing();
    }

    [[nodiscard]] PathPhase next(unsigned width, unsigned height, FrameOptions const& options, PathPhaseTiming timing = {},
                                 FrameExecution execution = FrameExecution::Queued, std::size_t light_count = 1) {
        // Switching the layout mid-preview invalidates its partial coverage.
        // Completed history and the timing controller remain valid.
        bool const complete = options.path_complete_updates && execution == FrameExecution::Queued;
        if (limits_ != options.path_budget || complete_ != complete) {
            limits_ = options.path_budget;
            complete_ = complete;
            cancel_partial();
            reset_timing();
        }
        bool const preview = !complete && options.path_progressive_preview;
        if (samples_ == 0U && preview_ != preview) {
            cancel_partial();
            preview_ = preview;
        }
        bool const adaptive = options.path_phase_target_ms > 0;
        if (adaptive != adaptive_) {
            // A fixed capture must never inherit an interactive phase grid.
            if (!adaptive && batch_ != 0U)
                cancel_partial();
            reset_timing();
            adaptive_ = adaptive;
        }
        auto const limit = path_sample_limit(options);
        if (samples_ >= limit) {
            cancel_partial();
            return {};
        }
        if (batch_ > limit - samples_) {
            cancel_partial();
        }
        if (batch_ == 0U) {
            // Start immediately, then pay the fractional deficit over subsequent
            // submissions, including submissions spent on the same batch.
            credit_ += static_cast<double>(options.reference_samples_per_frame);
            batch_ = std::min(static_cast<unsigned>(std::ceil(credit_)), limit - samples_);
            credit_ -= std::ceil(credit_);
            if (batch_ == 0U)
                return {};
            // Keep the stride immutable until every pixel of this batch was
            // visited. A new measurement only affects the next complete grid.
            if (adaptive)
                adjust_budget(options.path_phase_target_ms, timing);
            // Camera-only reservoirs still enumerate all analytic lights after the
            // first scattering event. Bound that work before any timing arrives.
            // Keep the timing controller independent of the light ceiling.
            bool const reference = options.output == Output::PathReference;
            bool const all_hits = !reference && (options.light_selection == AnalyticLightSelection::UniformAllHits ||
                                                 options.light_selection == AnalyticLightSelection::WorldAllHits);
            bool const sampled_primary = !reference && options.direct_light_sampling != scene::DirectLightSampling::Exhaustive;
            auto const lights = std::max<std::size_t>(1U, std::min<std::size_t>(light_count, bounce_slots) * limits_.light_weight);
            auto const bounces = options.reference_bounces;
            auto const work = all_hits ? bounces : (sampled_primary ? 1U : lights) + lights * (bounces - 1U);
            work_per_path_ = static_cast<unsigned>(work);
            light_slots_ = static_cast<unsigned>(limits_.submission_slots * bounces / work);
            // Keep at least one pixel and all its samples together, even
            // when a single path costs more than the weighted estimate.
            phase_budget_ = std::max(batch_ * bounces, std::min(budget_, light_slots_));
            auto pixels = std::max(1U, phase_budget_ / (batch_ * bounces));
            // A camera cut resets credit. Bound the very first interactive
            // preview spatially so repeated cuts cannot bypass a subpixel rate.
            if (!complete && execution != FrameExecution::Wait &&
                (options.output == Output::PathReference || (options.path_transport && options.output == Output::Lighting)) &&
                options.reference_samples_per_frame < 1.F) {
                auto const target = std::ceil(double(width) * height * options.reference_samples_per_frame);
                pixels = std::min(pixels, std::max(1U, static_cast<unsigned>(target)));
            }
            stride_ = 1U;
            while (extent(width, 0) * extent(height, 0) > pixels)
                ++stride_;
            // Later tiles can fill more rows without changing the preview grid.
            auto const tile_height = pixels / std::max(1U, extent(width, 0));
            rows_ = samples_ == 0U && preview_ ? std::min(height, stride_) : (height + tile_height - 1U) / tile_height;
        } else if (!complete) {
            credit_ = std::min(0., credit_ + static_cast<double>(options.reference_samples_per_frame));
        }
        auto const columns = std::min(width, stride_);
        auto const rows = rows_;
        PathPhase  result{.samples = batch_,
                          .index = phase_,
                          .count = columns * rows,
                          .bounce_budget = phase_budget_,
                          .controller_slots = budget_,
                          .light_slots = light_slots_,
                          .work_per_path = work_per_path_,
                          .timing_generation = adaptive ? generation_ : 0U,
                          .timing_frame = timing_frame_};
        if (samples_ == 0U && preview_) {
            result.stride = stride_;
            preview_offset(result, columns, rows);
            result.width = extent(width, result.x);
            result.height = extent(height, result.y);
        } else {
            // Distribute the remainder to the first tiles.
            auto const column = phase_ % columns;
            auto const row = phase_ / columns;
            result.x = column * (width / columns) + std::min(column, width % columns);
            result.y = row * (height / rows) + std::min(row, height % rows);
            result.width = extent(width, column);
            result.height = height / rows + static_cast<unsigned>(row < height % rows);
        }
        return result;
    }

    void finish(PathPhase const& phase) {
        if (phase.samples == 0U)
            return;
        if (phase.completed_samples() != 0U) {
            samples_ += phase.samples;
            batch_ = phase_ = 0U;
        } else {
            ++phase_;
        }
    }

    [[nodiscard]] unsigned samples() const { return samples_; }
    [[nodiscard]] unsigned phase() const { return phase_; }

private:
    // Visit each anchor once, coarse to fine. At each scale the even/even
    // anchors already exist. Skip empty quadrants on clipped or narrow grids.
    static void preview_offset(PathPhase& phase, unsigned columns, unsigned rows) {
        if (!phase.index)
            return;
        auto index = phase.index - 1U;
        for (auto span = std::bit_floor(phase.stride - 1U); span; span >>= 1U) {
            auto const pitch = 2U * span;
            for (unsigned quadrant : {3U, 1U, 2U}) {
                auto const x = (quadrant & 1U) ? span : 0U;
                auto const y = (quadrant & 2U) ? span : 0U;
                if (x >= columns || y >= rows)
                    continue;
                auto const across = (columns - x + pitch - 1U) / pitch;
                auto const down = (rows - y + pitch - 1U) / pitch;
                if (index < across * down) {
                    phase.x = x + index % across * pitch;
                    phase.y = y + index / across * pitch;
                    return;
                }
                index -= across * down;
            }
        }
    }

    void reset_timing() {
        ++generation_;
        timing_frame_ = 0;
        budget_ = limits_.submission_slots;
    }
    void adjust_budget(double target_ms, PathPhaseTiming const& timing) {
        if (timing.generation != generation_ || timing.frame <= timing_frame_ || timing.slots == 0U || !(timing.milliseconds > 0.) ||
            !std::isfinite(timing.milliseconds))
            return;
        timing_frame_ = timing.frame;
        // Estimate throughput from the work actually dispatched (including
        // edge phases), never from the ceiling. Small timing fluctuations
        // should not switch the interleave pattern back and forth.
        auto const ratio = target_ms / timing.milliseconds;
        if (ratio >= 1. - limits_.dead_band && ratio <= 1. + limits_.dead_band)
            return;
        auto const goal = static_cast<double>(timing.slots) * ratio;
        auto const low = std::max<double>(limits_.minimum_slots, std::ceil(double(budget_) * limits_.shrink_limit));
        auto const high = std::min<double>(limits_.submission_slots, double(budget_) * limits_.growth_limit);
        budget_ = static_cast<unsigned>(std::clamp(goal, low, high));
    }
    void cancel_partial() {
        phase_ = batch_ = 0U;
        credit_ = 0.;
    }
    [[nodiscard]] unsigned extent(unsigned length, unsigned offset) const { return (length - offset + stride_ - 1U) / stride_; }

    unsigned      samples_ = 0, phase_ = 0, batch_ = 0, stride_ = 1, rows_ = 1;
    double        credit_ = 0;
    PathBudget    limits_;
    bool          complete_ = false;
    unsigned      light_slots_ = 0, work_per_path_ = 0;
    unsigned      budget_ = bounce_slots, phase_budget_ = bounce_slots;
    std::uint64_t generation_ = 0, timing_frame_ = 0;
    bool          adaptive_ = false, preview_ = true;
};
} // namespace tajs::renderer
