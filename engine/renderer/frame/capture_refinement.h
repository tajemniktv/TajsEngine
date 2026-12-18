#pragma once

#include "engine/renderer/frame/renderer.h"

#include <algorithm>
#include <format>
#include <stdexcept>

namespace tajs::renderer {
inline void apply_synchronous_overrides(FrameOptions& frame) {
    frame.path_phase_target_ms = 0;
    frame.path_restart_at_target = false;
    frame.reproject_light_proposals = false;
}

// A frozen capture uses the finite budget even when the interactive view
// accumulates continuously. A batch advances across one or more submissions.
class CaptureRefinement {
public:
    explicit CaptureRefinement(FrameOptions options) : options_(options), path_(frame_uses_path_transport(options)) {
        options_.continuous_reference = false;
        apply_synchronous_overrides(options_);
        if (path_) {
            options_.reference_samples_per_frame = std::max(1.F, options_.reference_samples_per_frame);
        }
    }

    [[nodiscard]] FrameOptions const& options() const { return options_; }

    static void require_available(FramePlan const& plan) {
        if (plan.available()) {
            return;
        }
        if (plan.output_producer.fallback == FrameFallback::LightSlotUnavailable)
            throw std::runtime_error("Shadow visibility requires a valid light slot in the current scene.");
        if (plan.output_producer.fallback == FrameFallback::IndirectViewUnavailable) {
            throw std::runtime_error("Requested indirect contribution unavailable. Check the effective providers and surface attachments.");
        }
        if (plan.output_producer.fallback == FrameFallback::NonTriangleMediumTransport) {
            throw std::runtime_error("A path frame cannot combine raster-only primitives with medium interfaces.");
        }
        auto const reason = fallback_label(plan.output_producer.fallback);
        if (plan.output_producer.fallback != FrameFallback::None && !reason.empty())
            throw std::runtime_error(std::string(reason.begin(), reason.end()));
        throw std::runtime_error("The selected output has no available producer.");
    }

    // Call once after each submitted capture frame has completed.
    [[nodiscard]] bool complete(Renderer const& renderer) {
        auto const& plan = renderer.frame_plan();
        require_available(plan);
        if (path_) {
            auto const target = plan.effective.reference_samples;
            auto const samples = renderer.path_samples();
            auto const phase = renderer.path_phase();
            if (samples != target &&
                (samples > target || samples < previous_samples_ || (samples == previous_samples_ && phase <= previous_phase_))) {
                throw std::runtime_error(std::format("Path capture did not advance toward its {} SPP target ({} before, {} after).", target,
                                                     previous_samples_, samples));
            }
            previous_samples_ = samples;
            previous_phase_ = phase;
            if (samples < target) {
                return false;
            }
        }
        // A final probe refresh may still occupy this frame's reflection
        // slots. Let a frozen capture use the same allowance as a warm view.
        auto const& work = plan.indirect;
        bool const  competing = work.probe_queries != 0U && work.reflection_slots < work.reflection_pixels;
        // A sparse unjittered capture must visit the entire permutation once.
        // Jittered views reconstruct over time and never retain this texture.
        bool const filling = work.accumulates_reflections && work.reflection_retained < work.reflection_pixels - work.reflection_slots;
        if (renderer.probes_pending() == 0U && renderer.shadows_pending() == 0U && !renderer.temporal_pending() && !competing && !filling) {
            return true;
        }
        // A stationary view can refresh one probe and shadow slice at a time,
        // followed by temporal jitter after the last coverage change.
        auto const cycle = filling ? (work.reflection_pixels - 1U) / work.reflection_slots : 0U;
        if (++refinement_frames_ > probe_cell_count + scene::RenderSettings::max_shadow_updates_per_frame + 128U + cycle) {
            throw std::runtime_error("Capture lighting updates or temporal history did not settle.");
        }
        return false;
    }

private:
    FrameOptions options_;
    bool         path_;
    unsigned     previous_samples_ = 0;
    unsigned     previous_phase_ = 0;
    unsigned     refinement_frames_ = 0;
};
} // namespace tajs::renderer
