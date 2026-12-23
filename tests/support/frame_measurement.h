#pragma once

#include "tests/support/assertions.h"

#include "engine/renderer/diagnostics/completed_frame.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <memory>
#include <span>
#include <vector>

namespace tajs::test {

struct FrameCost {
    double                                      total_ms = 0;
    std::array<double, renderer::stages.size()> pass_ms{};
};

[[nodiscard]] inline FrameCost frame_cost(renderer::CompletedRenderFrame const& frame) {
    auto const& gpu = frame.gpu;
    require(frame.status == diagnostics::Status::Valid && gpu.status == diagnostics::Status::Valid, "Invalid frame or GPU timing");
    require(!frame.ray_counters.instrumented && !frame.plan.effective.secondary.measure && !frame.plan.effective.shadow_receiver &&
                !frame.shadow_receiver && frame.plan.effective.depth_prediction != renderer::DepthPrediction::Measure,
            "Instrumented frame in GPU timing sample");
    require(gpu.frequency != 0, "Missing GPU timestamp frequency");
    require(gpu.ticks.size() == renderer::stages.size() + 1U, "Incomplete GPU timestamp sequence");

    FrameCost    cost{};
    double const ms_per_tick = 1000.0 / static_cast<double>(gpu.frequency);
    for (std::size_t i = 0; i < cost.pass_ms.size(); ++i) {
        require(gpu.ticks[i] <= gpu.ticks[i + 1], "GPU timestamps out of order");
        cost.pass_ms[i] = static_cast<double>(gpu.ticks[i + 1] - gpu.ticks[i]) * ms_per_tick;
    }
    cost.total_ms = static_cast<double>(gpu.ticks.back() - gpu.ticks.front()) * ms_per_tick;
    return cost;
}

inline void require_path_batch(std::span<std::shared_ptr<renderer::CompletedRenderFrame const> const> frames, unsigned sample_begin,
                               unsigned samples) {
    require(frames.size() == 1U, "Each path update must use one scene submission.");
    auto const& frame = *frames.front();
    require(frame.status == diagnostics::Status::Valid && frame.plan.executes(renderer::Stage::Reference) &&
                frame.path_sample_begin == sample_begin && frame.path_samples_generated == samples &&
                frame.path_samples_total == sample_begin + samples,
            "Invalid completed path sample range.");
    require(frame.workload.pixel_samples == std::uint64_t{frame.render_width} * frame.render_height * samples,
            "The completed path frame did not cover the expected pixel samples.");
}

[[nodiscard]] inline double percentile(std::span<double const> values, double fraction) {
    require(fraction >= 0.0 && fraction <= 1.0, "Percentile fraction outside [0, 1]");
    require(!values.empty(), "Empty percentile sample");
    require(std::ranges::all_of(values, [](double value) { return std::isfinite(value); }), "Nonfinite percentile sample");
    std::vector<double> sorted(values.begin(), values.end());
    std::ranges::sort(sorted);
    auto const rank = static_cast<std::size_t>(std::ceil(fraction * static_cast<double>(sorted.size())));
    return sorted[rank == 0 ? 0 : rank - 1];
}

} // namespace tajs::test
