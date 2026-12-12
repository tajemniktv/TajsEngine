#pragma once

#include "engine/renderer/frame/frame_options.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace tajs::renderer {
// A phase traces one pixel in each stride x stride block. The first phase
// covers the whole view, even when the camera is changing every update.
struct PathPhase {
    unsigned samples = 0;
    unsigned stride = 1;
    unsigned index = 0;
    unsigned count = 1;
    unsigned x = 0, y = 0;
    unsigned width = 0, height = 0;

    [[nodiscard]] unsigned completed_samples() const { return index + 1U == count ? samples : 0U; }
    [[nodiscard]] std::uint64_t pixel_samples() const { return std::uint64_t{width} * height * samples; }
};

class PathSchedule {
public:
    // Limit requested bounce slots, not elapsed time. The cost of one ray
    // varies with traversal, the material and how many lights it must visit.
    static constexpr unsigned bounce_slots = 128U * 1024U;

    [[nodiscard]] PathPhase next(unsigned width, unsigned height, FrameOptions const& options) {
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
            auto const pixels = bounce_slots / (batch_ * options.reference_bounces);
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
        return {batch_, stride_, phase_, columns * rows, x, y, extent(width, x), extent(height, y)};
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
    void cancel_partial() {
        phase_ = batch_ = 0U;
        credit_ = 0.;
    }
    [[nodiscard]] unsigned extent(unsigned length, unsigned offset) const { return (length - offset + stride_ - 1U) / stride_; }

    unsigned samples_ = 0, phase_ = 0, batch_ = 0, stride_ = 1;
    double   credit_ = 0;
};
} // namespace tajs::renderer
