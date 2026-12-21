#include "engine/graphics/diagnostics/options.h"
#include "tests/native/renderer/direct_light_fixture.h"
#include "tests/support/frame_measurement.h"
#include "tests/support/graphics.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <utility>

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
    double                       final_sum = 0;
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
        EXPECT_GT(sum, 0.) << "The visible bank must light the receiver";
        squared_error += error;
        energy += power;
        if (!index) {
            first_error = std::sqrt(error / power);
        }
        final_error = std::sqrt(error / power);
        final_sum = sum;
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
    graphics::Device device(test::validation());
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
        auto const before = viewer.last_recorded_frame_id();
        viewer.draw(initial.camera, frame);
        auto phases = viewer.diagnostics_history(before);
        test::require_path_batch(phases, start, batch);
        EXPECT_EQ(phases.back()->frame_id, viewer.last_recorded_frame_id());
        for (auto const& phase : phases) {
            EXPECT_EQ(phase->plan.effective.direct_light_sampling, mode);
            EXPECT_EQ(phase->ray_counters.instrumented, options.ray_counters);
        }
        require(!HasFailure(), "Invalid direct-light batch.");
        return phases;
    };
    // Bound the complete renderer interval, including proposal history reads,
    // resampling, final visibility, accumulation and preview. Exclude CPU waits
    // and the independent capture, publication and counter replay submissions.
    auto const elapsed = [](auto const& phases) {
        double result = 0;
        for (auto const& phase : phases) {
            result += test::frame_cost(*phase).total_ms;
        }
        return result;
    };

    std::array<platform::LinearImage, 2> truth;
    for (unsigned state = 0; state < worlds.size(); ++state) {
        test::publish(viewer, worlds[state], true);
        for (unsigned start = 0; start < reference_spp; start += max_batch) {
            draw(Exhaustive, start, max_batch);
        }
        truth[state] = viewer.capture_linear(frame.output);
    }

    // Mirroring the blocker exposes the opposite 16 lights at half power
    // over a symmetric white receiver. The fixture supplies this expectation
    // independently of the exhaustive path. Allow sampling noise, but require
    // a response closer to half power than to darkness or an unchanged image.
    auto const check_switch = [](double initial_sum, double changed_sum) {
        ASSERT_GT(initial_sum, 0.);
        EXPECT_GT(changed_sum, initial_sum * .25);
        EXPECT_LT(changed_sum, initial_sum * .75);
    };
    auto const rgb_sum = [](platform::LinearImage const& image) {
        double sum = 0;
        for (std::size_t i = 0; i < image.pixels.size(); ++i)
            if (i % 4 != 3)
                sum += image.pixels[i];
        return sum;
    };
    check_switch(rgb_sum(truth[0]), rgb_sum(truth[1]));

    // Keep the exhaustive control above. Compare proposal strategies
    // on identical interactive camera rays and raw accumulated radiance.
    frame.output = renderer::Output::Lighting;
    frame.path_transport = true;
    frame.primary_visibility = tajs::scene::PrimaryVisibility::SoftwareRay;
    constexpr std::array                                 modes{Exhaustive, Reservoir, ReservoirReuse};
    std::array<std::array<Measurement, 2>, modes.size()> results{};
    for (unsigned m = 0; m < modes.size(); ++m) {
        SCOPED_TRACE(m);
        auto const mode = modes[m];
        // Calibrate outside the measured sequence. End on the changed world
        // so the initial publication always invalidates the pilot history.
        std::array<double, 2> cost{};
        for (unsigned state = 0; state < worlds.size(); ++state) {
            test::publish(viewer, worlds[state], true);
            constexpr unsigned pilot = 8;
            draw(mode, 0, pilot);
            cost[state] = elapsed(draw(mode, pilot, pilot)) / pilot;
            if (!(cost[state] > 0)) {
                GTEST_SKIP() << "GPU timer cannot resolve the pilot batch.";
            }
        }
        for (unsigned state = 0; state < worlds.size(); ++state) {
            test::publish(viewer, worlds[state], true);
            auto& measured = results[m][state];
            SCOPED_TRACE(state);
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
                measured.ms += elapsed(draw(mode, samples, batch));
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
        check_switch(results[m][0].final_sum, results[m][1].final_sum);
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
                for (auto const& phase : draw(mode, samples, batch)) {
                    auto const& counters = phase->ray_counters;
                    ASSERT_EQ(counters.status, diagnostics::Status::Valid);
                    measured.candidates += counters.values[15];
                    measured.proposals += counters.values[16];
                    measured.visibility += counters.values[17];
                }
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

    // Force optical transport without stochastic scattering. Every pixel
    // still reaches the receiver and can reuse its first sample's row.
    initial.camera.medium_absorption = {.01F, .02F, .03F};
    test::publish(viewer, initial, true);
    frame.reproject_light_proposals = true;
    std::uint64_t candidates = 0, proposals = 0, visibility = 0;
    for (auto const& optical : draw(ReservoirReuse, 0, 2)) {
        ASSERT_TRUE(optical->plan.complex_path_transport);
        EXPECT_FALSE(optical->plan.effective.reproject_light_proposals);
        EXPECT_EQ(optical->plan.direct_sampling_fallback, renderer::FrameFallback::None);
        ASSERT_EQ(optical->ray_counters.status, diagnostics::Status::Valid);
        candidates += optical->ray_counters.values[15];
        proposals += optical->ray_counters.values[16];
        visibility += optical->ray_counters.values[17];
    }
    EXPECT_EQ(candidates, side * side * 2U * 8U);
    EXPECT_EQ(proposals, side * side);
    EXPECT_EQ(visibility, side * side * 2U);
}
constexpr unsigned poses = 5;

struct MotionError {
    double        sum = 0, squared = 0, stale = 0, change = 0, gpu_ms = 0;
    std::uint64_t values = 0, exposed = 0, reused = 0, candidates = 0, visibility = 0;

    // Ghost coefficient projects the current residual onto the old-to-new
    // reference difference at disocclusions. 1 means fully stale, 0 no
    // component in that direction. Never feed these masks to the renderer.
    unsigned observe(platform::LinearImage const& image, platform::LinearImage const& reference, platform::LinearImage const& previous,
                     renderer::SurfaceIdImage const& ids, renderer::SurfaceIdImage const& previous_ids,
                     platform::LinearImage const& motion) {
        require(image.pixels.size() == side * side * 4U && reference.pixels.size() == image.pixels.size() &&
                    previous.pixels.size() == image.pixels.size() && ids.pixels.size() == side * side &&
                    motion.pixels.size() == image.pixels.size(),
                "Expected a complete motion comparison frame.");
        unsigned matched = 0;
        for (unsigned p = 0; p < side * side; ++p) {
            auto const base = 4U * p;
            auto const x = (static_cast<float>(p % side) + .5F) / side + motion.pixels[base];
            auto const y = (static_cast<float>(p / side) + .5F) / side + motion.pixels[base + 1U];
            if (previous_ids.pixels.empty() || !(motion.pixels[base + 3] > 0) || !(x >= 0 && x < 1 && y >= 0 && y < 1))
                continue;
            auto const source = static_cast<unsigned>(y * side) * side + static_cast<unsigned>(x * side);
            bool const disoccluded = ids.pixels[p] != previous_ids.pixels[source];
            matched += !disoccluded && p != source ? 1U : 0U;
            exposed += disoccluded ? 1U : 0U;
            for (unsigned channel = 0; channel < 3; ++channel) {
                double const target = reference.pixels[base + channel];
                double const error = image.pixels[base + channel] - target;
                sum += error;
                squared += error * error;
                ++values;
                if (disoccluded) {
                    auto const delta = previous.pixels[source * 4U + channel] - target;
                    stale += error * delta;
                    change += delta * delta;
                }
            }
        }
        return matched;
    }

    void report(char const* name) const {
        auto const mean = sum / static_cast<double>(values);
        std::cout << name << " moving RGB residual mean/variance " << mean << "/" << squared / static_cast<double>(values) - mean * mean
                  << ", disocclusion ghost coefficient " << stale / change << " over " << exposed << " pixels, " << gpu_ms / poses
                  << " GPU ms/view, proposals/reuse/visibility " << candidates << "/" << reused << "/" << visibility << '\n';
    }
};

TEST(RendererDirectLightHardware, MovingProposalReprojection) {
    using namespace renderer;
    graphics::Device device(test::validation());
    if (!device.timestamp_frequency()) {
        GTEST_SKIP() << "The motion comparison needs GPU timestamps.";
    }
    RestoreDiagnostics restore;
    auto               options = restore.saved;
    options.gpu_timestamps = true;
    options.ray_counters = false;
    graphics::configure_graphics_diagnostics(options);
    Renderer view(device, test::shader_assets());
    view.resize(side, side);
    auto world = test::direct_light::two_banks();
    world.camera.projection_kind = scene::CameraProjection::Perspective;
    world.camera.vertical_fov_degrees = 15.F;
    world.sections[0].material.double_sided = true;
    test::publish(view, world, true);
    auto const pose = [&](unsigned index) {
        auto camera = world.camera;
        camera.position.x = .1F - .05F * static_cast<float>(index);
        return camera;
    };
    // Independently jittered camera rays, exhaustive lights and no reused
    // row, surface or radiance at any reference pose.
    FrameOptions frame;
    frame.output = Output::PathReference;
    frame.reference_bounces = 1;
    frame.reference_samples = reference_spp;
    frame.reference_samples_per_frame = max_batch;
    std::array<platform::LinearImage, poses> truth;
    for (unsigned i = 0; i < poses; ++i) {
        view.reset_surface_history();
        for (unsigned start = 0; start < reference_spp; start += max_batch)
            view.draw(pose(i), frame);
        ASSERT_EQ(view.path_samples(), reference_spp);
        truth[i] = view.capture_linear(frame.output);
    }
    frame.output = Output::Lighting;
    frame.path_transport = true;
    frame.capture_guides = true;
    frame.reference_samples = 1;
    frame.reference_samples_per_frame = 1;
    auto const draw = [&](unsigned i) {
        view.camera_moved();
        view.draw(pose(i), frame, FrameExecution::Queued);
        device.wait_idle();
        view.collect_diagnostics();
        auto const result = view.latest_completed_frame();
        require(result && result->frame_id == view.last_recorded_frame_id() && result->status == diagnostics::Status::Valid &&
                    result->plan.path_uses_surface() && result->path_sample_begin == 0 && result->path_samples_generated == 1 &&
                    result->plan.effective.reproject_light_proposals == frame.reproject_light_proposals &&
                    result->ray_counters.instrumented == options.ray_counters,
                "Expected one complete raster-primary sample per pose.");
        return result;
    };
    std::array<MotionError, 2>  results{};
    std::array<unsigned, poses> matches{};
    for (bool instrument : {false, true}) {
        options.ray_counters = instrument;
        graphics::configure_graphics_diagnostics(options);
        for (bool reproject : {false, true}) {
            auto& error = results[reproject ? 1U : 0U];
            frame.direct_light_sampling = reproject ? ReservoirReuse : Reservoir;
            frame.reproject_light_proposals = reproject;
            draw(0); // Keep PSO creation and the instrumentation switch out of the measured sequence.
            view.reset_surface_history();
            SurfaceIdImage previous_ids;
            std::uint64_t  previous_frame = 0;
            for (unsigned i = 0; i < poses; ++i) {
                auto const result = draw(i);
                EXPECT_EQ(result->light_proposal_source_frame, reproject ? previous_frame : 0U);
                previous_frame = result->frame_id;
                if (instrument) {
                    auto const& counters = result->ray_counters;
                    ASSERT_EQ(counters.status, diagnostics::Status::Valid);
                    EXPECT_EQ(counters.values[15], 8U * side * side);
                    EXPECT_EQ(counters.values[17], side * side);
                    EXPECT_LE(counters.values[16], reproject ? matches[i] : 0U);
                    if (reproject && i == 1U) {
                        EXPECT_EQ(counters.values[16], matches[i]);
                    }
                    error.candidates += counters.values[15];
                    error.reused += counters.values[16];
                    error.visibility += counters.values[17];
                } else {
                    auto const& gpu = result->gpu;
                    ASSERT_EQ(gpu.status, diagnostics::Status::Valid);
                    ASSERT_GT(gpu.frequency, 0U);
                    ASSERT_EQ(gpu.ticks.size(), stages.size() + 1U);
                    error.gpu_ms += 1000. * static_cast<double>(gpu.ticks.back() - gpu.ticks.front()) / static_cast<double>(gpu.frequency);
                    auto       ids = view.capture_surface_ids();
                    auto const matched = error.observe(view.capture_linear(frame.output), truth[i], truth[i ? i - 1 : 0], ids, previous_ids,
                                                       view.capture_linear(Output::MotionVectors));
                    if (reproject) {
                        EXPECT_EQ(matched, matches[i]);
                    } else {
                        matches[i] = matched;
                    }
                    previous_ids = std::move(ids);
                }
            }
        }
    }
    ASSERT_GT(results[1].reused, 0U);
    ASSERT_EQ(results[0].visibility, results[1].visibility);
    ASSERT_EQ(results[0].candidates, results[1].candidates);
    for (auto const& result : results) {
        ASSERT_GT(result.exposed, 0U);
        ASSERT_GT(result.change, 0.);
        ASSERT_TRUE(std::isfinite(result.squared));
        // On exposed pixels the old-reference squared error minus the
        // current-reference squared error is change - 2*stale. A fully stale
        // image can have finite error and exactly the right work counts.
        EXPECT_LT(2. * result.stale, result.change) << "Newly visible surfaces must be closer to current radiance than reprojected history";
    }
    results[0].report("Independent");
    results[1].report("One-hop");

    // A transform with no useful motion, a large jump, changed lighting
    // or a changed receiver all require an independent sample.
    EXPECT_EQ(draw(poses - 1U)->ray_counters.values[16], 0U);
    EXPECT_EQ(draw(0)->ray_counters.values[16], 0U);
    std::swap(world.lights.front(), world.lights.back());
    test::publish(view, world, true);
    EXPECT_EQ(draw(1)->ray_counters.values[16], 0U);
    world.sections[0].material.roughness = .33F;
    test::publish(view, world, true);
    EXPECT_EQ(draw(2)->ray_counters.values[16], 0U);
    // A multi-sample draw can reuse rows within a pixel, but cannot
    // import a row from the prior view or become the next view's source.
    frame.reference_samples = 2;
    frame.reference_samples_per_frame = 2;
    view.camera_moved();
    view.draw(pose(3), frame, FrameExecution::Queued);
    device.wait_idle();
    view.collect_diagnostics();
    ASSERT_TRUE(view.latest_completed_frame());
    EXPECT_EQ(view.latest_completed_frame()->path_samples_generated, 2U);
    EXPECT_EQ(view.latest_completed_frame()->light_proposal_source_frame, 0U);
    frame.reference_samples = 1;
    frame.reference_samples_per_frame = 1;
    EXPECT_EQ(draw(4)->light_proposal_source_frame, 0U);
}
} // namespace
