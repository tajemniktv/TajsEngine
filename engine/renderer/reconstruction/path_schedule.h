#pragma once

#include "engine/renderer/frame/frame_options.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace tajs::renderer {
// A phase traces one pixel in each stride x stride block. The first phase
// covers the whole view, even when the camera is changing every update.
struct PathPhase {
    unsigned      samples = 0;
    unsigned      stride = 1;
    unsigned      index = 0;
    unsigned      count = 1;
    unsigned      x = 0, y = 0;
    unsigned      width = 0, height = 0;
    unsigned      bounce_budget = 0;
    std::uint64_t timing_generation = 0, timing_frame = 0;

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
    static constexpr unsigned bounce_slots = 128U * 1024U;
    static constexpr unsigned minimum_slots = bounce_slots / 32U;

    void reset() {
        samples_ = 0;
        cancel_partial();
        reset_timing();
    }

    [[nodiscard]] PathPhase next(unsigned width, unsigned height, FrameOptions const& options, PathPhaseTiming timing = {},
                                 FrameExecution execution = FrameExecution::Queued, std::size_t light_count = 1) {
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
            auto const lights = std::clamp<std::size_t>(light_count, 1U, bounce_slots);
            auto const bounces = options.reference_bounces;
            auto const work = all_hits ? bounces : (sampled_primary ? 1U : lights) + lights * (bounces - 1U);
            auto const ceiling = static_cast<unsigned>(bounce_slots * bounces / work);
            phase_budget_ = adaptive ? std::min(budget_, ceiling) : ceiling;
            auto pixels = std::max(1U, phase_budget_ / (batch_ * bounces));
            // A camera cut resets credit. Bound the very first interactive
            // preview spatially so repeated cuts cannot bypass a subpixel rate.
            if (execution != FrameExecution::Wait &&
                (options.output == Output::PathReference || (options.path_transport && options.output == Output::Lighting)) &&
                options.reference_samples_per_frame < 1.F) {
                auto const target = std::ceil(double(width) * height * options.reference_samples_per_frame);
                pixels = std::min(pixels, std::max(1U, static_cast<unsigned>(target)));
            }
            stride_ = 1U;
            while (extent(width, 0) * extent(height, 0) > pixels)
                ++stride_;
        } else {
            credit_ = std::min(0., credit_ + static_cast<double>(options.reference_samples_per_frame));
        }
        auto const columns = std::min(width, stride_);
        auto const rows = std::min(height, stride_);
        auto const x = phase_ % columns;
        auto const y = phase_ / columns;
        return {batch_,
                stride_,
                phase_,
                columns * rows,
                x,
                y,
                extent(width, x),
                extent(height, y),
                phase_budget_,
                adaptive ? generation_ : 0U,
                timing_frame_};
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
    void reset_timing() {
        ++generation_;
        timing_frame_ = 0;
        budget_ = bounce_slots;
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
        if (ratio >= .9 && ratio <= 1.1)
            return;
        auto const goal = static_cast<double>(timing.slots) * ratio;
        auto const low = std::max(minimum_slots, budget_ / 2U);
        auto const high = std::min(bounce_slots, budget_ * 2U);
        budget_ = static_cast<unsigned>(std::clamp(goal, static_cast<double>(low), static_cast<double>(high)));
    }
    void cancel_partial() {
        phase_ = batch_ = 0U;
        credit_ = 0.;
    }
    [[nodiscard]] unsigned extent(unsigned length, unsigned offset) const { return (length - offset + stride_ - 1U) / stride_; }

    unsigned      samples_ = 0, phase_ = 0, batch_ = 0, stride_ = 1;
    double        credit_ = 0;
    unsigned      budget_ = bounce_slots, phase_budget_ = bounce_slots;
    std::uint64_t generation_ = 0, timing_frame_ = 0;
    bool          adaptive_ = false;
};
} // namespace tajs::renderer
