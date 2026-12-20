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

inline void require_path_batch(std::span<std::shared_ptr<renderer::CompletedRenderFrame const> const> phases, unsigned sample_begin,
                               unsigned samples) {
    require(!phases.empty(), "Missing completed path batch.");
    auto const& last = *phases.back();
    require(phases.size() == last.path_phase_count, "Missing submissions in the path batch.");
    std::uint64_t pixel_samples = 0;
    for (std::size_t i = 0; i < phases.size(); ++i) {
        auto const&    phase = *phases[i];
        unsigned const generated = i + 1 == phases.size() ? samples : 0U;
        require(phase.status == diagnostics::Status::Valid && phase.plan.executes(renderer::Stage::Reference) && phase.path_phase == i &&
                    phase.path_phase_count == phases.size() && phase.path_sample_begin == sample_begin &&
                    phase.path_samples_generated == generated && phase.path_samples_total == sample_begin + generated &&
                    phase.render_width == last.render_width && phase.render_height == last.render_height,
                "Invalid phase in the completed path batch.");
        pixel_samples += phase.workload.pixel_samples;
    }
    require(pixel_samples == std::uint64_t{last.render_width} * last.render_height * samples,
            "The completed path batch did not cover the expected pixel samples.");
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
