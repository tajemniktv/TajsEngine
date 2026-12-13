#pragma once

#include "engine/renderer/frame/renderer.h"

#include <algorithm>
#include <format>
#include <stdexcept>

namespace tajs::renderer {
// A frozen capture uses the finite budget even when the interactive view
// accumulates continuously. A batch advances across one or more submissions.
class CaptureRefinement {
public:
    explicit CaptureRefinement(FrameOptions options) : options_(options), path_(frame_uses_path_transport(options)) {
        options_.continuous_reference = false;
        options_.path_phase_target_ms = 0;
        options_.reproject_light_proposals = false;
        if (path_) {
            options_.reference_samples_per_frame = std::max(1.F, options_.reference_samples_per_frame);
        }
    }

    [[nodiscard]] FrameOptions const& options() const { return options_; }

    // Call once after each submitted capture frame has completed.
    [[nodiscard]] bool complete(Renderer const& renderer) {
        auto const& plan = renderer.frame_plan();
        if (!plan.available()) {
            throw std::runtime_error(path_ ? "The path reference requires a published ray scene."
                                           : "The selected output requires a published ray scene.");
        }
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
        bool const temporal = !path_ && options_.output == Output::Lighting &&
                              (options_.temporal_antialiasing || options_.fsr_quality != 0U) && renderer.temporal_pending();
        if (renderer.probes_pending() == 0U && renderer.shadows_pending() == 0U && !temporal) {
            return true;
        }
        // A stationary view can refresh one probe and shadow slice at a time,
        // followed by temporal jitter after the last coverage change.
        if (++refinement_frames_ > probe_cell_count + scene::RenderSettings::max_shadow_updates_per_frame + 128U) {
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
