#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"
#include "tests/native/renderer/direct_light_fixture.h"
#include "engine/graphics/diagnostics/options.h"
#include "engine/renderer/frame/capture_refinement.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
using namespace tajs;

using tajs::test::require;

void verify_reconstruction(renderer::Renderer& renderer, graphics::Device& device) {
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    world.lights.front().properties.direction = {0, 0, -1};
    world.lights.front().properties.intensity = 0.3F;
    auto receiver = test::section(1);
    test::set_scale(receiver, {4, 4, 0.2F});
    receiver.material.roughness = 0.8F;
    receiver.material.base_color = {0.65F, 0.45F, 0.3F};
    world.sections.push_back(receiver);
    static_cast<void>(test::publish(renderer, world, true));

    renderer::FrameOptions frame;
    frame.path_transport = true;
    frame.primary_visibility = tajs::scene::PrimaryVisibility::SoftwareRay;
    frame.reference_samples = 5;
    frame.reference_bounces = 2;
    frame.reference_samples_per_frame = 3;
    renderer.draw(world.camera, frame);
    require(renderer.path_samples() == 3, "A path frame must add its authored sample budget.");
    auto const first_batch = renderer.capture_linear(frame.output);
    EXPECT_THROW(static_cast<void>(renderer.capture_linear(renderer::Output::PathReference)), std::invalid_argument);
    renderer.prepare(world.camera, frame);
    static_cast<void>(device.begin());
    renderer.record(world.camera, frame);
    device.cancel_recording();
    EXPECT_EQ(renderer.path_samples(), 0U);
    EXPECT_THROW(static_cast<void>(renderer.capture_linear(frame.output)), std::logic_error);
    renderer.draw(world.camera, frame);
    require(renderer.path_samples() == 3 && renderer.capture_linear(frame.output).pixels == first_batch.pixels,
            "An interrupted path batch must restart from the first samples without reading the canceled target.");
    renderer.draw(world.camera, frame);
    require(renderer.path_samples() == 5, "The last path batch must stop exactly at the capture sample limit.");
    auto const batched = renderer.capture_linear(frame.output);
    renderer.draw(world.camera, frame);
    require(renderer.path_samples() == 5 && !renderer.frame_plan().executes(renderer::Stage::Reference),
            "A saturated sample budget must preserve its last image without more transport work.");
    require(renderer.capture_linear(frame.output).pixels == batched.pixels,
            "Cached path output must use the latest submitted batch rather than sample-count parity.");

    renderer.reset_surface_history();
    frame.reference_samples_per_frame = 1;
    for (unsigned sample = 0; sample < frame.reference_samples; ++sample) {
        renderer.draw(world.camera, frame);
    }
    auto const sequential = renderer.capture_linear(frame.output);
    for (std::size_t index = 0; index < batched.pixels.size(); ++index) {
        auto const value = sequential.pixels[index];
        require(std::isfinite(value) && std::abs(value - batched.pixels[index]) <= 0.00002F * std::max(1.0F, std::abs(value)),
                "Grouping the same sample sequence into different frame budgets must preserve accumulated radiance.");
    }

    renderer.reset_surface_history();
    frame.reference_samples_per_frame = 0.25F;
    for (unsigned index = 0; index < 17; ++index) {
        renderer.draw(world.camera, frame);
        require(renderer.path_samples() == index / 4U + 1U &&
                    renderer.frame_plan().executes(renderer::Stage::Reference) == (index % 4U == 0U),
                "A quarter sample per frame starts with a preview, advances once every four frames, and skips transport in between.");
    }
    require(renderer.capture_linear(frame.output).pixels == sequential.pixels,
            "Skipped frames must preserve ping-pong history and the weights of the same sample sequence.");
    auto moved = world.camera;
    moved.position.x += 0.1F;
    renderer.draw(moved, frame);
    require(renderer.path_samples() == 1 && renderer.frame_plan().executes(renderer::Stage::Reference),
            "A new camera view must receive an immediate sample at a fractional rate.");

    renderer.reset_surface_history();
    frame.reference_samples = 4;
    frame.reference_samples_per_frame = .5F;
    for (unsigned index = 0; index < 10; ++index) {
        renderer.draw(world.camera, frame);
        require(renderer.path_samples() == std::min(4U, 1U + index / 2U) &&
                    renderer.frame_plan().executes(renderer::Stage::Reference) == (index < 8 && index % 2 == 0),
                "Half SPP/frame should show a first preview and settle at four SPP.");
    }
    renderer.reset_surface_history();
    frame.reference_samples = 1;
    frame.reference_samples_per_frame = 1.F;
    renderer.draw(world.camera, frame);
    auto const raw = renderer.capture_linear(frame.output);
    auto const full_preview = renderer.capture();
    renderer.reset_surface_history();
    // At 41x31 a 0.08 rate selects a 4x4 grid. A scanline order or
    // single-pixel replacement leaves stale strips after four phases.
    frame.reference_samples_per_frame = .08F;
    for (unsigned step = 1; step <= 4; ++step) {
        renderer.draw(world.camera, frame, renderer::FrameExecution::WaitSingle);
        if (step != 1 && step != 4)
            continue;
        auto const span = step == 1 ? 4U : 2U;
        auto const preview = renderer.capture();
        ASSERT_EQ(preview.size(), 41U * 31U * 4U);
        ASSERT_EQ(full_preview.size(), preview.size());
        for (unsigned y = 0; y < 31; ++y)
            for (unsigned x = 0; x < 41; ++x) {
                unsigned const anchor = (y / span * span * 41U + x / span * span) * 4U;
                for (unsigned channel = 0; channel < 3; ++channel)
                    ASSERT_EQ(preview[(y * 41U + x) * 4U + channel], full_preview[anchor + channel]) << step << " at " << x << "," << y;
            }
    }
    // A mid-preview switch must restart coverage, leave unvisited tiles
    // black and publish exactly the original sample when the grid finishes.
    frame.path_progressive_preview = false;
    renderer.draw(world.camera, frame, renderer::FrameExecution::WaitSingle);
    ASSERT_EQ(renderer.path_phase(), 1U);
    EXPECT_FALSE(renderer.frame_plan().executes(renderer::Stage::PathResolve));
    auto const tiled_preview = renderer.capture();
    ASSERT_EQ(tiled_preview.size(), full_preview.size());
    for (unsigned y = 0; y < 31; ++y)
        for (unsigned x = 0; x < 41; ++x)
            for (unsigned channel = 0; channel < 3; ++channel) {
                unsigned const i = (y * 41U + x) * 4U + channel;
                ASSERT_EQ(tiled_preview[i], x < 11 && y < 8 ? full_preview[i] : 0U) << x << "," << y;
            }
    for (unsigned i = 1; i < 16 && renderer.path_phase(); ++i)
        renderer.draw(world.camera, frame, renderer::FrameExecution::WaitSingle);
    ASSERT_EQ(renderer.path_samples(), 1U);
    EXPECT_TRUE(renderer.capture_linear(frame.output).pixels == raw.pixels);
    frame.path_progressive_preview = true;
    renderer.reset_surface_history();
    frame.reference_samples_per_frame = .125F;
    for (auto const& camera : {moved, world.camera}) {
        renderer.draw(camera, frame, renderer::FrameExecution::WaitSingle);
        ASSERT_EQ(renderer.path_phase(), 1U);
        ASSERT_EQ(renderer.path_samples(), 0U);
    }
    // At 41x31 the largest 3x3 phase has 154 pixels and fits the 159 pixel ceiling.
    for (unsigned phase = 1; phase < 9; ++phase) {
        renderer.draw(world.camera, frame, renderer::FrameExecution::WaitSingle);
        ASSERT_EQ(renderer.path_phase(), (phase + 1U) % 9U);
    }
    ASSERT_EQ(renderer.path_samples(), 1U);
    ASSERT_EQ(renderer.capture_linear(frame.output).pixels, raw.pixels);
    frame.reference_samples_per_frame = 1.F;
    auto const raw_display = renderer.capture();
    frame.reference_denoise = true;
    renderer.draw(world.camera, frame);
    require(renderer.path_samples() == 1 && !renderer.frame_plan().executes(renderer::Stage::Reference) &&
                renderer.frame_plan().executes(renderer::Stage::Denoise),
            "Enabling display denoising must use existing raw samples without restarting or advancing transport.");
    require(renderer.capture_linear(frame.output).pixels == raw.pixels,
            "Display denoising must never feed its filtered radiance back into raw path accumulation.");
    require(renderer.capture() != raw_display, "The enabled denoiser must actually filter a noisy path display.");
    frame.reference_denoise = false;
    renderer.draw(world.camera, frame);
    require(renderer.path_samples() == 1 && renderer.capture() == raw_display,
            "Disabling denoising must recover the exact unfiltered display from the retained raw history.");
    frame.reference_denoise = true;
    frame.output = renderer::Output::PathReference;
    renderer.draw(world.camera, frame);
    EXPECT_TRUE(renderer.frame_plan().executes(renderer::Stage::Reference));
    EXPECT_EQ(renderer.latest_completed_frame()->path_sample_begin, 0U);
    EXPECT_TRUE(renderer.capture_linear(frame.output).pixels == raw.pixels);
    require(!renderer.frame_plan().executes(renderer::Stage::Denoise) && renderer.capture() == raw_display,
            "The temporary reference output must expose raw transport even when the project's normal path display is denoised.");
    renderer.draw(world.camera, frame);
    EXPECT_FALSE(renderer.frame_plan().executes(renderer::Stage::Reference));
    frame.output = renderer::Output::Lighting;
    renderer.draw(world.camera, frame);
    EXPECT_TRUE(renderer.frame_plan().executes(renderer::Stage::Reference));
    EXPECT_TRUE(renderer.frame_plan().executes(renderer::Stage::Denoise));
    EXPECT_EQ(renderer.latest_completed_frame()->path_sample_begin, 0U);
    frame.reference_denoise = false;
    for (bool visibility_buffer : {true, false, true}) {
        frame.primary_visibility = visibility_buffer ? tajs::scene::PrimaryVisibility::Raster : tajs::scene::PrimaryVisibility::SoftwareRay;
        renderer.draw(world.camera, frame);
        EXPECT_EQ(renderer.frame_plan().effective.visibility_buffer(), visibility_buffer);
        EXPECT_TRUE(renderer.frame_plan().executes(renderer::Stage::Reference));
        EXPECT_EQ(renderer.latest_completed_frame()->path_sample_begin, 0U);
    }
}

void verify_proposal_isolation(renderer::Renderer& view, graphics::Device& device) {
    using namespace renderer;
    auto world = test::direct_light::two_banks();
    test::publish(view, world, true);
    FrameOptions frame;
    frame.reference_bounces = 1;
    frame.reference_samples = 1;
    frame.output = Output::PathReference;
    view.draw(world.camera, frame);
    auto const clean = view.capture_linear(frame.output);

    frame.output = Output::Lighting;
    frame.path_transport = true;
    frame.direct_light_sampling = scene::DirectLightSampling::ReservoirReuse;
    frame.reproject_light_proposals = true;
    auto const submit = [&]() {
        view.draw(world.camera, frame, FrameExecution::Queued);
        device.wait_idle();
        view.collect_diagnostics();
        return view.latest_completed_frame();
    };
    world.camera.position.x += .001F;
    auto const first = submit();
    ASSERT_TRUE(first);
    world.camera.position.x -= .001F;
    auto const reused = submit();
    ASSERT_TRUE(reused);
    ASSERT_EQ(reused->light_proposal_source_frame, first->frame_id);
    frame.output = Output::PathReference;
    auto const reference = submit();
    ASSERT_TRUE(reference);
    EXPECT_EQ(reference->light_proposal_source_frame, 0U);
    EXPECT_FALSE(reference->plan.effective.reproject_light_proposals);
    EXPECT_EQ(reference->plan.effective.direct_light_sampling, scene::DirectLightSampling::Exhaustive);
    EXPECT_TRUE(view.capture_linear(frame.output).pixels == clean.pixels);
    frame.output = Output::Lighting;
    auto const resumed = submit();
    ASSERT_TRUE(resumed);
    EXPECT_EQ(resumed->light_proposal_source_frame, 0U);
}
} // namespace

TEST(RendererPathBudget, MissingDuplicateAndPreCutTimingsDoNotDriveTheBudget) {
    using renderer::PathSchedule;
    renderer::FrameOptions options;
    options.path_phase_target_ms = 2.F;
    options.reference_samples = 32;
    options.reference_bounces = 1;
    PathSchedule schedule;
    auto const   step = [&](renderer::PathPhaseTiming timing = {}) {
        auto const phase = schedule.next(64, 64, options, timing);
        EXPECT_EQ(phase.completed_samples(), 1U);
        schedule.finish(phase);
        return phase;
    };
    auto const initial = step();
    ASSERT_EQ(initial.bounce_budget, PathSchedule::bounce_slots);
    auto const                generation = initial.timing_generation;
    renderer::PathPhaseTiming slow{generation, 1, initial.pixel_samples(), 15.};
    auto const                reduced = step(slow);
    EXPECT_EQ(reduced.bounce_budget, initial.bounce_budget / 2);
    EXPECT_EQ(step(slow).bounce_budget, reduced.bounce_budget);
    EXPECT_EQ(step().bounce_budget, reduced.bounce_budget);
    for (double invalid : {0., -1., std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()}) {
        auto const phase = step({generation, 2, initial.pixel_samples(), invalid});
        EXPECT_EQ(phase.bounce_budget, reduced.bounce_budget);
        EXPECT_EQ(phase.timing_frame, 1U);
    }
    for (unsigned frame = 2; frame <= 6; ++frame) {
        slow.frame = frame;
        EXPECT_EQ(step(slow).bounce_budget, std::max(PathSchedule::minimum_slots, PathSchedule::bounce_slots >> frame));
    }
    auto const cheap = step({generation, 7, initial.pixel_samples(), .05});
    EXPECT_EQ(cheap.bounce_budget, PathSchedule::minimum_slots * 2U);
    EXPECT_EQ(step(slow).timing_frame, 7U);
    schedule.reset();
    slow.frame = 8;
    auto const cut = step(slow);
    EXPECT_NE(cut.timing_generation, generation);
    EXPECT_EQ(cut.timing_frame, 0U);
    EXPECT_EQ(cut.bounce_budget, PathSchedule::bounce_slots);
    EXPECT_EQ(schedule.samples(), 1U);
    options.path_budget.submission_slots = 16384;
    options.path_budget.minimum_slots = 8192;
    options.path_budget.dead_band = .25F;
    options.path_budget.shrink_limit = .75F;
    options.path_budget.growth_limit = 1.25F;
    auto const tuned = step(slow);
    EXPECT_EQ(tuned.bounce_budget, 16384U);
    auto const next = tuned.timing_generation;
    EXPECT_EQ(step({next, 1, 4096, 2.5}).bounce_budget, 16384U);
    EXPECT_EQ(step({next, 2, 4096, 20.}).bounce_budget, 12288U);
    EXPECT_EQ(step({next, 3, 4096, 20.}).bounce_budget, 9216U);
    EXPECT_EQ(step({next, 4, 4096, 20.}).bounce_budget, 8192U);
    EXPECT_EQ(step({next, 5, 4096, .05}).bounce_budget, 10240U);
    schedule.reset();
    options.path_complete_updates = true;
    options.path_transport = true;
    options.reference_samples_per_frame = .25F;
    options.path_budget.light_weight = 2;
    unsigned pixels = 0;
    for (unsigned i = 0; i < 32 && !schedule.samples(); ++i) {
        auto const phase = schedule.next(129, 97, options, {}, renderer::FrameExecution::Queued, 4);
        EXPECT_EQ(phase.bounce_budget, 2048U);
        pixels += phase.pixel_samples();
        schedule.finish(phase);
    }
    EXPECT_EQ(pixels, 129U * 97U);
    for (unsigned i = 0; i < 3; ++i)
        EXPECT_EQ(schedule.next(129, 97, options).samples, 0U);
    EXPECT_EQ(schedule.next(129, 97, options).samples, 1U);
    EXPECT_EQ(schedule.samples(), 1U);
}

TEST(RendererPathBudget, FractionalRatePreservesEveryPixelAcrossBudgetChanges) {
    constexpr unsigned     width = 151, height = 113;
    renderer::FrameOptions options;
    options.reference_samples = 6;
    options.reference_bounces = 4;
    options.reference_samples_per_frame = .25F;
    options.path_phase_target_ms = 1.F;
    renderer::PathSchedule    schedule;
    renderer::PathPhaseTiming timing;
    std::vector<unsigned>     visits(width * height);
    unsigned                  skipped = 0, stride = 0, phases = 0, largest_batch = 0;
    for (unsigned frame = 1; frame <= 64 && schedule.samples() < options.reference_samples; ++frame) {
        auto const phase = schedule.next(width, height, options, timing);
        if (!phase.samples) {
            ++skipped;
            continue;
        }
        if (phase.index == 0) {
            stride = phase.stride;
            phases = phase.count;
            largest_batch = std::max(largest_batch, phases);
        }
        ASSERT_EQ(phase.stride, stride);
        ASSERT_EQ(phase.count, phases);
        ASSERT_EQ(phase.samples, 1U);
        ASSERT_LE(phase.pixel_samples() * options.reference_bounces, phase.bounce_budget);
        if (schedule.samples())
            EXPECT_EQ(phase.stride, 1U);
        for (unsigned j = 0; j < phase.height; ++j)
            for (unsigned i = 0; i < phase.width; ++i) {
                auto const y = phase.y + j * stride, x = phase.x + i * stride;
                ASSERT_LT(y, height);
                ASSERT_LT(x, width);
                ++visits[y * width + x];
            }
        auto const previous = schedule.samples();
        timing = {phase.timing_generation, frame, phase.pixel_samples() * options.reference_bounces, previous < 3 ? 20. : .05};
        schedule.finish(phase);
        if (phase.index + 1U == phase.count) {
            EXPECT_EQ(schedule.samples(), previous + 1U);
            EXPECT_TRUE(std::ranges::all_of(visits, [&](auto count) { return count == schedule.samples(); }));
        } else {
            EXPECT_EQ(schedule.samples(), previous);
        }
    }
    EXPECT_EQ(schedule.samples(), options.reference_samples);
    EXPECT_GT(skipped, 0U);
    EXPECT_GT(largest_batch, phases);
}

TEST(RendererPathReconstructionGpu, Contracts) {
    auto               validation = tajs::test::validation();
    graphics::Device   device(validation);
    renderer::Renderer renderer(device, tajs::test::shader_assets());
    renderer.resize(41, 31);
    verify_reconstruction(renderer, device);
    verify_proposal_isolation(renderer, device);
    device.wait_idle();
}

TEST(RendererPathReconstructionGpu, InteractivePhaseTargets) {
    using namespace renderer;
    graphics::Device device(test::validation());
    if (!device.timestamp_frequency()) {
        GTEST_SKIP() << "Phase feedback needs GPU timestamps.";
    }
    struct RestoreOptions {
        graphics::GraphicsDiagnosticsOptions saved = graphics::graphics_diagnostics_options();
        ~RestoreOptions() { graphics::configure_graphics_diagnostics(saved); }
    } restore;
    auto diagnostics_options = restore.saved;
    diagnostics_options.ray_counters = false;
    diagnostics_options.gpu_timestamps = false;
    graphics::configure_graphics_diagnostics(diagnostics_options);
    constexpr unsigned width = 151, height = 113;
    Renderer           view(device, test::shader_assets());
    view.resize(width, height);
    FrameOptions frame;
    frame.path_transport = true;
    frame.primary_visibility = tajs::scene::PrimaryVisibility::SoftwareRay;
    frame.reference_bounces = 4;
    frame.reference_samples = 8;
    frame.path_phase_target_ms = 1.F;
    auto world = test::direct_light::two_banks();
    test::publish(view, world, true);
    auto const submit = [&](scene::Camera const& camera) {
        view.draw(camera, frame, FrameExecution::Queued);
        device.wait_idle();
        view.collect_diagnostics();
        return view.latest_completed_frame();
    };
    auto const missing = submit(world.camera);
    ASSERT_TRUE(missing);
    EXPECT_FALSE(missing->timings.measured(Stage::Reference));
    diagnostics_options.gpu_timestamps = true;
    graphics::configure_graphics_diagnostics(diagnostics_options);
    auto const measured = submit(world.camera);
    ASSERT_TRUE(measured);
    ASSERT_TRUE(measured->timings.measured(Stage::Reference));
    EXPECT_EQ(measured->path_timing_frame, 0U);
    auto moved = world.camera;
    moved.position.x += .1F;
    auto const cut = submit(moved);
    ASSERT_TRUE(cut);
    EXPECT_NE(measured->path_timing_generation, cut->path_timing_generation);
    EXPECT_EQ(cut->path_timing_frame, 0U);
    EXPECT_EQ(cut->path_sample_begin, 0U);
    frame.output = Output::PathReference;
    auto const reference = submit(moved);
    ASSERT_TRUE(reference);
    EXPECT_EQ(reference->path_sample_begin, 0U);
    EXPECT_EQ(reference->path_timing_frame, 0U);
    EXPECT_EQ(reference->path_timing_generation, 0U);
    ASSERT_GT(reference->workload.lights, 1U);
    EXPECT_EQ(reference->path_bounce_budget, PathSchedule::bounce_slots / reference->workload.lights);
    EXPECT_GT(reference->path_phase_count, 1U);
    frame.output = Output::Lighting;
    auto const resumed = submit(moved);
    ASSERT_TRUE(resumed);
    EXPECT_EQ(resumed->path_sample_begin, 0U);
    EXPECT_NE(resumed->path_timing_generation, cut->path_timing_generation);
    EXPECT_EQ(resumed->path_timing_frame, 0U);

    for (unsigned lights : {32U, 1U}) {
        if (lights == 1)
            world.lights = {world.lights.back()};
        test::publish(view, world, true);
        view.reset_surface_history();
        frame.output = Output::PathReference;
        frame.path_phase_target_ms = 0;
        for (unsigned i = 0; i < frame.reference_samples; ++i)
            view.draw(world.camera, frame);
        auto const fixed = view.capture_linear(frame.output);
        frame.path_phase_target_ms = .25F;
        view.reset_surface_history();
        // A fixed reference batch may span several exhaustive-light phases.
        auto const phases = submit(world.camera)->path_phase_count;
        ASSERT_GT(phases, 0U);
        ASSERT_LE(phases, 25U);
        for (unsigned i = 1; i < frame.reference_samples * phases; ++i)
            view.draw(world.camera, frame, FrameExecution::Queued);
        ASSERT_EQ(view.path_samples(), frame.reference_samples);
        device.wait_idle();
        view.collect_diagnostics();
        EXPECT_EQ(view.frame_plan().effective.path_phase_target_ms, 0.F);
        EXPECT_TRUE(view.capture_linear(frame.output).pixels == fixed.pixels);
        frame.output = Output::Lighting;
        view.reset_surface_history();
        view.draw(world.camera, frame);
        EXPECT_EQ(view.frame_plan().effective.path_phase_target_ms, 0.F);

        for (float target : {.25F, 8.F}) {
            frame.path_phase_target_ms = target;
            view.reset_surface_history();
            auto const start = view.last_recorded_frame_id();
            // Use the ordinary queued path throughout the run. Drain only
            // after the last complete sample, then read the recorded timings.
            unsigned submissions = 0;
            while (view.path_samples() < frame.reference_samples && submissions < frame.reference_samples * 25U) {
                view.draw(world.camera, frame, FrameExecution::Queued);
                ++submissions;
            }
            device.wait_idle();
            view.collect_diagnostics();
            auto const records = view.diagnostics_history(start);
            ASSERT_EQ(records.size(), submissions);
            ASSERT_EQ(view.path_samples(), frame.reference_samples);
            std::vector<double> phase_ms, record_ms;
            std::uint64_t       total = 0;
            unsigned            samples = 0, updates = 0;
            for (auto const& completed : records) {
                ASSERT_EQ(completed->status, diagnostics::Status::Valid);
                ASSERT_TRUE(completed->timings.measured(Stage::Reference));
                EXPECT_EQ(completed->plan.effective.path_phase_target_ms, target);
                EXPECT_LE(completed->workload.pixel_samples * frame.reference_bounces, completed->path_bounce_budget);
                EXPECT_EQ(completed->path_sample_begin, samples);
                total += completed->workload.pixel_samples;
                bool const ended = completed->path_phase + 1U == completed->path_phase_count;
                EXPECT_EQ(completed->path_samples_generated, ended ? 1U : 0U);
                samples += ended ? 1U : 0U;
                EXPECT_EQ(completed->path_samples_total, samples);
                if (ended)
                    EXPECT_EQ(total, std::uint64_t{samples} * width * height);
                if (completed->path_timing_frame) {
                    EXPECT_GT(completed->path_timing_frame, start);
                    EXPECT_LT(completed->path_timing_frame, completed->frame_id);
                    ++updates;
                }
                phase_ms.push_back(completed->timings.stage(Stage::Reference));
                record_ms.push_back(diagnostics::milliseconds(completed->record_begin_ticks, completed->record_end_ticks));
            }
            EXPECT_GT(updates, 0U);
            EXPECT_EQ(samples, frame.reference_samples);
            EXPECT_TRUE(view.capture_linear(frame.output).pixels == fixed.pixels);
            std::ranges::sort(phase_ms);
            std::ranges::sort(record_ms);
            auto const p95 = (submissions * 95U - 1U) / 100U;
            std::cout << lights << " lights, target " << target << " ms, phase p50/p95 " << phase_ms[(submissions - 1) / 2] << "/"
                      << phase_ms[p95] << " ms, CPU record p95 " << record_ms[p95] << " ms, " << samples << " complete spp in "
                      << submissions << " submissions\n";
        }
    }

    // Match the raw sample sequence through motion, a cut and rest. A partial
    // phase counts work, but never completes a pixel sample by itself.
    frame.reference_samples = 4;
    frame.reference_samples_per_frame = 1;
    std::array<platform::LinearImage, 3> raw;
    for (bool interactive : {false, true}) {
        frame.output = interactive ? Output::Lighting : Output::PathReference;
        frame.path_phase_target_ms = interactive ? .25F : 8.F;
        frame.reference_denoise = interactive;
        frame.fsr_quality = interactive ? 2 : 0;
        view.reset_surface_history();
        for (unsigned pose = 0; pose < raw.size(); ++pose) {
            auto camera = world.camera;
            camera.position.x += pose == 2 ? 1.3F : static_cast<float>(pose) * .12F;
            if (pose == 2) {
                view.reset_surface_history();
            } else if (pose != 0) {
                view.camera_moved();
            }
            unsigned const target = pose == 2 ? frame.reference_samples : 1U;
            unsigned       iterations = 0;
            std::uint64_t  coverage = 0;
            double         gpu_ms = 0;
            do {
                auto const completed = submit(camera);
                ASSERT_TRUE(completed);
                ASSERT_TRUE(completed->timings.measured(Stage::Reference));
                ASSERT_EQ(completed->plan.effective.fsr_quality, 0U);
                if (iterations == 0) {
                    ASSERT_EQ(completed->path_sample_begin, 0U);
                    EXPECT_EQ(completed->path_timing_frame, 0U);
                }
                gpu_ms += completed->timings.stage(Stage::Reference);
                coverage += completed->workload.pixel_samples;
                ASSERT_LT(++iterations, 128U);
            } while (view.path_samples() < target);
            ASSERT_EQ(view.path_samples(), target);
            EXPECT_EQ(coverage, static_cast<std::uint64_t>(width) * height * target);
            auto const image = view.capture_linear(frame.output);
            if (interactive) {
                EXPECT_TRUE(image.pixels == raw[pose].pixels) << "Raw sample stream changed at pose " << pose;
            } else {
                raw[pose] = image;
            }
            std::cout << "Path route interactive=" << interactive << " pose=" << pose << " spp=" << view.path_samples()
                      << " coverage=" << coverage << " submissions=" << iterations << " reference_ms=" << gpu_ms << '\n';
        }
    }
}

TEST(RendererPathReconstructionGpu, ProgressiveViewAndExactCapture) {
    graphics::Device   device(test::validation());
    renderer::Renderer view(device, test::shader_assets());
    constexpr unsigned width = 151U, height = 113U;
    view.resize(width, height);
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    auto receiver = test::section(1);
    test::set_scale(receiver, {4, 4, .2F});
    receiver.material.base_color = {.45F, .25F, .1F};
    world.sections.push_back(receiver);
    static_cast<void>(test::publish(view, world, true));

    renderer::FrameOptions frame;
    frame.output = renderer::Output::PathReference;
    frame.reference_bounces = 4;
    frame.reference_samples = 4;
    frame.reference_samples_per_frame = 2;
    auto submit = [&]() {
        view.draw(world.camera, frame, renderer::FrameExecution::Queued);
        device.wait_idle();
        view.collect_diagnostics();
        return view.latest_completed_frame();
    };
    ASSERT_TRUE(submit());
    ASSERT_EQ(view.path_phase(), 1U);
    EXPECT_EQ(view.path_samples(), 0U);
    EXPECT_THROW(static_cast<void>(view.capture_linear(frame.output)), std::invalid_argument);
    // Cross both boundaries during matching fixed-budget software-primary
    // batches. Neither side may continue the other's partially traced grid.
    frame.path_transport = true;
    frame.primary_visibility = tajs::scene::PrimaryVisibility::SoftwareRay;
    for (auto output : {renderer::Output::Lighting, renderer::Output::PathReference}) {
        frame.output = output;
        auto const record = submit();
        ASSERT_TRUE(record);
        EXPECT_EQ(record->path_phase, 0U);
        EXPECT_EQ(record->path_phase_count, 4U);
        EXPECT_EQ(view.path_phase(), 1U);
        EXPECT_THROW(static_cast<void>(view.capture_linear(frame.output)), std::invalid_argument);
    }
    frame.path_transport = false;
    frame.primary_visibility = tajs::scene::PrimaryVisibility::Raster;
    world.camera.position.x += .2F;
    renderer::CaptureRefinement refinement(frame);
    for (unsigned batch = 0; batch < 2; ++batch) {
        std::uint64_t  total = 0;
        auto const     previous = batch ? view.capture_linear(frame.output).pixels : std::vector<float>{};
        auto const     display = batch ? view.capture() : std::vector<std::uint8_t>{};
        unsigned const submissions = batch ? 2U : 4U;
        for (unsigned phase = 0; phase < submissions; ++phase) {
            bool const last = phase + 1U == submissions;
            auto const record = submit();
            ASSERT_TRUE(record);
            EXPECT_EQ(record->path_phase, phase);
            EXPECT_EQ(record->path_phase_count, submissions);
            EXPECT_LE(record->workload.pixel_samples * frame.reference_bounces, renderer::PathSchedule::bounce_slots);
            EXPECT_EQ(record->plan.executes(renderer::Stage::PathResolve), batch == 0);
            EXPECT_EQ(record->timings.measured(renderer::Stage::PathResolve),
                      batch == 0 && record->timings.measured(renderer::Stage::Reference));
            EXPECT_EQ(record->path_samples_generated, last ? 2U : 0U);
            total += record->workload.pixel_samples;
            EXPECT_EQ(refinement.complete(view), batch == 1U && last);
            if (batch && !last) {
                EXPECT_EQ(view.capture_linear(frame.output).pixels, previous);
                EXPECT_TRUE(view.capture() == display);
            }
        }
        EXPECT_EQ(total, 2U * width * height);
    }
    auto const tiled = view.capture_linear(frame.output);
    ASSERT_EQ(view.path_samples(), 4U);
    auto const queued_frame = view.latest_completed_frame();
    ASSERT_EQ(queued_frame->stage_shader(renderer::Stage::Reference), "PathGenerate-compressed8.dxil");
    EXPECT_EQ(queued_frame->path_kernels, (std::vector<std::string>{"PathAdvance-compressed8.dxil", "PathTraverse-compressed8.dxil",
                                                                    "PathShade-compressed8.dxil", "PathShadow-compressed8.dxil",
                                                                    "PathContinue-compressed8.dxil", "PathAccumulate-compressed8.dxil"}));
    // A duplicate or missing survivor can corrupt a single pixel even when
    // aggregate work and mean radiance match. Compare every channel.
    frame.path_wavefront = false;
    view.reset_surface_history();
    view.draw(world.camera, frame);
    view.draw(world.camera, frame);
    ASSERT_EQ(view.path_samples(), 4U);
    ASSERT_TRUE(view.latest_completed_frame()->path_kernels.empty());
    ASSERT_TRUE(view.latest_completed_frame()->stage_shader(renderer::Stage::Reference).starts_with("TraceReference"));
    auto const fused = view.capture_linear(frame.output);
    ASSERT_EQ(tiled.pixels.size(), fused.pixels.size());
    for (std::size_t i = 0; i < fused.pixels.size(); ++i)
        ASSERT_NEAR(tiled.pixels[i], fused.pixels[i], .00002F * std::max(1.F, std::abs(fused.pixels[i]))) << i;
    frame.path_wavefront = true;
    view.reset_surface_history();
    frame.reference_samples_per_frame = 1;
    for (unsigned sample = 0; sample < frame.reference_samples; ++sample) {
        view.draw(world.camera, frame);
        ASSERT_EQ(view.path_samples(), sample + 1U);
        ASSERT_EQ(view.latest_completed_frame()->path_phase_count, 1U);
        EXPECT_FALSE(view.latest_completed_frame()->timings.measured(renderer::Stage::PathResolve));
    }
    auto const whole = view.capture_linear(frame.output);
    ASSERT_EQ(tiled.pixels.size(), whole.pixels.size());
    for (std::size_t i = 0; i < whole.pixels.size(); ++i) {
        ASSERT_NEAR(tiled.pixels[i], whole.pixels[i], .00002F * std::max(1.F, std::abs(whole.pixels[i]))) << i;
    }

    frame.path_seed = 123456;
    frame.path_restart_at_target = true;
    view.draw(world.camera, frame);
    ASSERT_EQ(view.path_samples(), 1U);
    auto seeded = view.capture_linear(frame.output);
    frame.path_seed = 123457;
    view.draw(world.camera, frame);
    ASSERT_EQ(view.path_samples(), 1U);
    EXPECT_NE(view.capture_linear(frame.output).pixels, seeded.pixels);
    frame.path_seed = 123456;
    view.draw(world.camera, frame);
    ASSERT_EQ(view.path_samples(), 1U);
    EXPECT_EQ(view.capture_linear(frame.output).pixels, seeded.pixels);
    ASSERT_FALSE(view.frame_plan().effective.path_restart_at_target);
    frame.path_restart_at_target = false;

    view.reset_surface_history();
    frame.output = renderer::Output::Lighting;
    frame.path_transport = true;
    frame.reference_denoise = true;
    frame.reference_samples_per_frame = 2;
    view.draw(world.camera, frame);
    ASSERT_EQ(view.path_samples(), 2U);
    EXPECT_TRUE(view.frame_plan().executes(renderer::Stage::Denoise));
    auto const completed = view.capture_linear(frame.output);
    ASSERT_TRUE(submit());
    EXPECT_EQ(view.path_phase(), 1U);
    EXPECT_EQ(view.capture_linear(frame.output).pixels, completed.pixels);
    view.resize(41, 31);
    view.draw(world.camera, frame);
    EXPECT_EQ(view.path_samples(), 2U);
    EXPECT_EQ(view.path_phase(), 0U);
    frame.path_restart_at_target = true;
    ASSERT_FALSE(renderer::CaptureRefinement(frame).options().path_restart_at_target);
    // Frozen synchronous draws suppress interactive restart. Exercise the
    // same phased submissions used by a moving viewport.
    auto finish_batch = [&] {
        auto const    phases = view.latest_completed_frame()->path_phase_count;
        std::uint64_t total = 0;
        for (unsigned phase = 0; phase < phases; ++phase) {
            auto const record = submit();
            ASSERT_TRUE(record);
            ASSERT_TRUE(record->plan.effective.path_restart_at_target);
            total += record->workload.pixel_samples;
        }
        EXPECT_EQ(total, 2U * 41U * 31U);
    };
    finish_batch();
    ASSERT_EQ(view.path_samples(), 4U);
    finish_batch();
    ASSERT_EQ(view.path_samples(), 2U);
    frame.path_width = 32;
    frame.path_height = 24;
    frame.path_scale = .5F;
    view.draw(world.camera, frame);
    auto scaled = view.latest_completed_frame();
    ASSERT_TRUE(scaled);
    EXPECT_EQ(scaled->render_width, 16U);
    EXPECT_EQ(scaled->render_height, 12U);
    EXPECT_EQ(scaled->display_width, 41U);
    EXPECT_EQ(scaled->workload.pixel_samples, 2U * 16U * 12U);
    frame.output = renderer::Output::PathReference;
    view.draw(world.camera, frame);
    EXPECT_EQ(view.latest_completed_frame()->workload.pixel_samples, 2U * 41U * 31U);
    device.wait_idle();
}
