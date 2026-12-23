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
    frame.reference_samples_per_frame = 1.F;
    auto moved = world.camera;
    moved.position.x += 0.1F;
    renderer.draw(moved, frame);
    require(renderer.path_samples() == 1 && renderer.frame_plan().executes(renderer::Stage::Reference),
            "A new camera view must receive an immediate sample.");
    renderer.reset_surface_history();
    frame.reference_samples = 1;
    frame.reference_samples_per_frame = 1.F;
    renderer.draw(world.camera, frame);
    auto const raw = renderer.capture_linear(frame.output);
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

TEST(RendererPathReconstructionGpu, Contracts) {
    auto               validation = tajs::test::validation();
    graphics::Device   device(validation);
    renderer::Renderer renderer(device, tajs::test::shader_assets());
    renderer.resize(41, 31);
    verify_reconstruction(renderer, device);
    verify_proposal_isolation(renderer, device);
    device.wait_idle();
}

TEST(RendererPathReconstructionGpu, FullFrameAndExactCapture) {
    struct Restore {
        graphics::GraphicsDiagnosticsOptions saved = graphics::graphics_diagnostics_options();
        ~Restore() { graphics::configure_graphics_diagnostics(saved); }
    } restore;
    auto options = restore.saved;
    options.gpu_timestamps = true;
    options.detailed_gpu = true;
    options.ray_counters = false;
    graphics::configure_graphics_diagnostics(options);
    graphics::Device   device(test::validation());
    renderer::Renderer view(device, test::shader_assets());
    constexpr unsigned width = 641U, height = 419U;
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
    for (unsigned batch = 1; batch <= 2; ++batch) {
        auto const done = submit();
        ASSERT_TRUE(done);
        EXPECT_EQ(done->workload.pixel_samples, 2U * width * height);
        EXPECT_EQ(done->path_samples_total, 2U * batch);
        EXPECT_EQ(done->path_samples_generated, 2U);
        // Two samples at this extent cross the transient wavefront storage boundary.
        ASSERT_FALSE(done->path_bounces.empty());
        EXPECT_EQ(done->path_bounces.front().active, 2U * width * height);
    }
    auto const queued_image = view.capture_linear(frame.output);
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
    ASSERT_EQ(queued_image.pixels.size(), fused.pixels.size());
    for (std::size_t i = 0; i < fused.pixels.size(); ++i)
        ASSERT_NEAR(queued_image.pixels[i], fused.pixels[i], .00002F * std::max(1.F, std::abs(fused.pixels[i]))) << i;
    frame.path_wavefront = true;
    view.reset_surface_history();
    frame.reference_samples_per_frame = 1;
    for (unsigned sample = 0; sample < frame.reference_samples; ++sample) {
        view.draw(world.camera, frame);
        ASSERT_EQ(view.path_samples(), sample + 1U);
    }
    auto const whole = view.capture_linear(frame.output);
    ASSERT_EQ(queued_image.pixels.size(), whole.pixels.size());
    for (std::size_t i = 0; i < whole.pixels.size(); ++i) {
        ASSERT_NEAR(queued_image.pixels[i], whole.pixels[i], .00002F * std::max(1.F, std::abs(whole.pixels[i]))) << i;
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
    ASSERT_TRUE(submit());
    EXPECT_EQ(view.path_samples(), 4U);
    view.resize(41, 31);
    view.draw(world.camera, frame);
    EXPECT_EQ(view.path_samples(), 2U);
    frame.path_restart_at_target = true;
    ASSERT_FALSE(renderer::CaptureRefinement(frame).options().path_restart_at_target);
    auto finish_batch = [&] {
        auto const record = submit();
        ASSERT_TRUE(record);
        EXPECT_TRUE(record->plan.effective.path_restart_at_target);
        EXPECT_EQ(record->workload.pixel_samples, 2U * 41U * 31U);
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
