#include "engine/graphics/diagnostics/options.h"
#include "tests/native/renderer/direct_light_fixture.h"
#include "tests/support/graphics.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>

namespace {
using namespace tajs;
using test::require;
using Mode = scene::DirectLightSampling;
using enum scene::DirectLightSampling;
constexpr unsigned side = 48, frames = 4, max_batch = 32, reference_spp = 256;
static_assert(side * side * max_batch < renderer::PathSchedule::bounce_slots);

struct RestoreDiagnostics {
    graphics::GraphicsDiagnosticsOptions saved = graphics::graphics_diagnostics_options();
    ~RestoreDiagnostics() { graphics::configure_graphics_diagnostics(saved); }
};

struct Measurement {
    std::array<unsigned, frames> batches{};
    double                       ms = 0;
    double                       squared_error = 0, energy = 0, squared_change = 0;
    double                       first_error = 0, final_error = 0, mean_error = 0;
    std::uint64_t                candidates = 0, proposals = 0, visibility = 0;

    void observe(platform::LinearImage const& image, platform::LinearImage const& truth, platform::LinearImage const& previous,
                 unsigned index) {
        require(image.pixels.size() == side * side * 4U && image.pixels.size() == truth.pixels.size(),
                "Expected complete RGBA readbacks for both the estimate and reference.");
        double error = 0, power = 0, sum = 0, expected = 0;
        for (std::size_t i = 0; i < image.pixels.size(); ++i) {
            if (i % 4 == 3) {
                continue;
            }
            double const value = image.pixels[i], target = truth.pixels[i];
            error += (value - target) * (value - target);
            power += target * target;
            sum += value;
            expected += target;
            if (index) {
                double const delta = value - previous.pixels[i];
                squared_change += delta * delta;
            }
        }
        require(std::isfinite(error) && expected > 0, "Expected finite scene-linear radiance and a lit reference.");
        squared_error += error;
        energy += power;
        if (!index) {
            first_error = std::sqrt(error / power);
        }
        final_error = std::sqrt(error / power);
        mean_error = sum / expected - 1;
    }

    void report(std::string_view mode, unsigned state, double budget) const {
        std::cout << mode << (state ? " changed" : " initial") << " spp/frame";
        for (auto batch : batches) {
            std::cout << " " << batch;
        }
        std::cout << ", total GPU ms " << ms << ", deviation % " << 100 * (ms / budget - 1) << ", relative RGB RMSE (all/first/last) "
                  << std::sqrt(squared_error / energy) << "/" << first_error << "/" << final_error << ", last signed relative mean error "
                  << mean_error << ", relative RMS frame delta " << std::sqrt(squared_change * frames / (energy * (frames - 1)))
                  << ", candidates/reused/visibility " << candidates << "/" << proposals << "/" << visibility << '\n';
    }
};

TEST(RendererDirectLightHardware, MatchedGpuBudget) {
    if (test::use_warp()) {
        GTEST_SKIP() << "The direct-light cost study needs a hardware adapter.";
    }
    graphics::Device device(false, test::validation());
    if (!device.timestamp_frequency()) {
        GTEST_SKIP() << "The direct-light cost study needs GPU timestamps.";
    }
    RestoreDiagnostics restore;
    auto               options = restore.saved;
    options.gpu_timestamps = true;
    options.ray_counters = false;
    graphics::configure_graphics_diagnostics(options);

    renderer::Renderer viewer(device, test::shader_assets());
    viewer.resize(side, side);
    auto       initial = test::direct_light::two_banks();
    std::array worlds{initial, initial};
    test::direct_light::switch_banks(worlds[1]);
    renderer::FrameOptions frame;
    frame.output = renderer::Output::PathReference;
    frame.reference_bounces = 1;
    frame.reference_samples = reference_spp;
    auto const draw = [&](Mode mode, unsigned start, unsigned batch) {
        frame.direct_light_sampling = mode;
        frame.reference_samples_per_frame = static_cast<float>(batch);
        viewer.draw(initial.camera, frame);
        auto const result = viewer.latest_completed_frame();
        require(result && result->frame_id == viewer.last_recorded_frame_id() && result->status == diagnostics::Status::Valid &&
                    result->plan.effective.direct_light_sampling == mode && result->plan.executes(renderer::Stage::Reference) &&
                    result->path_phase_count == 1 && result->path_sample_begin == start && result->path_samples_generated == batch &&
                    result->ray_counters.instrumented == options.ray_counters,
                "Expected one completed direct-light batch with the requested sampling mode, history and instrumentation.");
        return result;
    };
    // Bound the complete renderer interval, including proposal history reads,
    // resampling, final visibility, accumulation and preview. Exclude CPU waits
    // and the independent capture, publication and counter replay submissions.
    auto const elapsed = [](renderer::CompletedRenderFrame const& result) {
        auto const& gpu = result.gpu;
        require(gpu.status == diagnostics::Status::Valid && gpu.frequency && gpu.ticks.size() == renderer::stages.size() + 1 &&
                    !result.ray_counters.instrumented,
                "Expected an uninstrumented full GPU timestamp span.");
        return 1000. * static_cast<double>(gpu.ticks.back() - gpu.ticks.front()) / static_cast<double>(gpu.frequency);
    };

    std::array<platform::LinearImage, 2> truth;
    for (unsigned state = 0; state < worlds.size(); ++state) {
        test::publish(viewer, worlds[state], true);
        for (unsigned start = 0; start < reference_spp; start += max_batch) {
            draw(Exhaustive, start, max_batch);
        }
        truth[state] = viewer.capture_linear(frame.output);
    }

    constexpr std::array                                 modes{Exhaustive, Reservoir, ReservoirReuse};
    std::array<std::array<Measurement, 2>, modes.size()> results{};
    for (unsigned m = 0; m < modes.size(); ++m) {
        auto const mode = modes[m];
        // Calibrate outside the measured sequence. End on the changed world
        // so the initial publication always invalidates the pilot history.
        std::array<double, 2> cost{};
        for (unsigned state = 0; state < worlds.size(); ++state) {
            test::publish(viewer, worlds[state], true);
            constexpr unsigned pilot = 8;
            draw(mode, 0, pilot);
            cost[state] = elapsed(*draw(mode, pilot, pilot)) / pilot;
            if (!(cost[state] > 0)) {
                GTEST_SKIP() << "GPU timer cannot resolve the pilot batch.";
            }
        }
        for (unsigned state = 0; state < worlds.size(); ++state) {
            test::publish(viewer, worlds[state], true);
            auto&                 measured = results[m][state];
            auto const            budget = results[0][state].ms;
            unsigned              samples = 0;
            platform::LinearImage previous;
            for (unsigned i = 0; i < frames; ++i) {
                // Exhaustive at one sample per draw sets the target. Correct
                // cumulative drift after every draw, retaining every sample.
                auto const remaining = budget * (i + 1) / frames - measured.ms;
                auto const proposed = std::round(remaining / cost[state]);
                auto const batch = mode == Exhaustive ? 1U : static_cast<unsigned>(std::clamp<double>(proposed, 1, max_batch));
                measured.batches[i] = batch;
                measured.ms += elapsed(*draw(mode, samples, batch));
                samples += batch;
                if (measured.ms > 0) {
                    cost[state] = measured.ms / samples;
                }
                auto image = viewer.capture_linear(frame.output);
                measured.observe(image, truth[state], previous, i);
                previous = std::move(image);
            }
            if (!(measured.ms > 0)) {
                GTEST_SKIP() << "GPU timer cannot resolve the measured workload.";
            }
        }
    }

    options.ray_counters = true;
    graphics::configure_graphics_diagnostics(options);
    std::cout << "32 point lights and one zero-power directional slot, 48x48, one bounce, " << reference_spp
              << " spp exhaustive reference per state.\n";
    for (unsigned m = 0; m < modes.size(); ++m) {
        auto const mode = modes[m];
        for (unsigned state = 0; state < worlds.size(); ++state) {
            test::publish(viewer, worlds[state], true);
            auto&    measured = results[m][state];
            unsigned samples = 0;
            for (auto const batch : measured.batches) {
                auto const counters = draw(mode, samples, batch)->ray_counters;
                ASSERT_EQ(counters.status, diagnostics::Status::Valid);
                measured.candidates += counters.values[15];
                measured.proposals += counters.values[16];
                measured.visibility += counters.values[17];
                samples += batch;
            }
            // Every primary hits the receiver. A reused row replaces one
            // fresh proposal after the first sample, including across draws.
            constexpr std::uint64_t pixels = side * side;
            // The common light table reserves row zero for the primary
            // directional light. Here it has zero power and never casts a ray.
            auto const active_lights = worlds[state].lights.size();
            ASSERT_EQ(active_lights, 32U);
            EXPECT_EQ(measured.candidates, pixels * samples * (mode == Exhaustive ? active_lights + 1U : 8U));
            EXPECT_EQ(measured.proposals, mode == ReservoirReuse ? pixels * (samples - 1) : 0U);
            EXPECT_EQ(measured.visibility, pixels * samples * (mode == Exhaustive ? active_lights : 1U));
            measured.report(scene::direct_light_sampling_names[static_cast<unsigned>(mode)], state, results[0][state].ms);
        }
        double const total = results[m][0].ms + results[m][1].ms;
        double const control = results[0][0].ms + results[0][1].ms;
        std::cout << scene::direct_light_sampling_names[static_cast<unsigned>(mode)] << " both states GPU ms " << total << ", deviation % "
                  << 100 * (total / control - 1) << '\n';
    }
}
} // namespace
