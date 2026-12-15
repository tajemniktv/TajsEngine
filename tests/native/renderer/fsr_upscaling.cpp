#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"
#include "engine/graphics/shaders/fsr_api.h"
#include "engine/platform/png.h"
#include "engine/renderer/indirect/probe_updates.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <ranges>
#include <stdexcept>
#include <vector>

namespace {
using namespace tajs;
using tajs::test::require;

void verify(graphics::Device& device, std::filesystem::path const& shaders) {
    renderer::Renderer view(device, shaders);
    view.resize(192U, 128U);
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    auto object = test::section(1U);
    object.material.unlit = true;
    object.material.base_color = {.2F, .4F, .7F};
    test::set_scale(object, {3, 3, .2F});
    world.sections.push_back(object);
    static_cast<void>(test::publish(view, world, true));
    renderer::FrameOptions frame{};
    frame.ambient_occlusion = false;
    frame.temporal_antialiasing = true;
    frame.fsr_quality = 2U;
    frame.fsr_sharpness = 0;
    view.draw(world.camera, frame);
    auto const initial = view.upscaling_status();
    require(initial.effective_quality == 2U && !initial.provider.empty(), "The FSR provider did not execute.");
    require(initial.render_width < initial.display_width && initial.render_height < initial.display_height,
            "Quality mode must reduce actual render resolution while preserving the display extent.");
    require(view.frame_plan().executes(renderer::Stage::Upscaling) && !view.frame_plan().executes(renderer::Stage::Reconstruction),
            "TAA and FSR must not accumulate the same image twice.");
    for (unsigned count = 0; view.temporal_pending() && count <= initial.jitter_phases; ++count)
        view.draw(world.camera, frame);
    require(!view.temporal_pending(), "A stationary FSR view must settle after its bounded jitter cycle.");
    auto const color = view.capture_linear();
    require(color.width == 192U && color.height == 128U && view.capture().size() == 192U * 128U * 4U,
            "Linear and display capture must use reconstructed display dimensions.");
    require(std::ranges::all_of(color.pixels, [](float value) { return std::isfinite(value); }), "FSR produced a non-finite sample.");
    auto const center = (64U * color.width + 96U) * 4U;
    for (unsigned channel = 0; channel < 3U; ++channel) {
        std::array const expected{.2F, .4F, .7F};
        require(std::abs(color.pixels[center + channel] - expected[channel]) < .025F,
                "FSR must preserve uniform scene-linear radiance without an extra gamma or exposure conversion.");
    }
    // A changed indirect estimate must invalidate FSR even on successive
    // frames with identical settings. Once the atlas settles it is reusable.
    auto probes = frame;
    probes.diffuse_indirect = scene::DiffuseIndirect::Probes;
    probes.probe_updates_per_frame = renderer::probe_cells_per_volume / 2U;
    view.draw(world.camera, probes);
    require(view.probes_pending(), "The first half of a probe volume must leave work pending.");
    auto const probe_resets = view.upscaling_status().resets;
    view.draw(world.camera, probes);
    require(!view.probes_pending() && view.frame_plan().lighting_history_invalidated && view.upscaling_status().resets == probe_resets + 1U,
            "The remaining probe updates must invalidate the previous FSR lighting history.");
    view.draw(world.camera, probes);
    require(!view.frame_plan().lighting_history_invalidated && view.upscaling_status().resets == probe_resets + 1U,
            "Reusing the completed probe atlas must allow FSR accumulation.");
    view.draw(world.camera, frame);
    auto const resets = view.upscaling_status().resets;
    for (unsigned step = 0; step < 3U; ++step) {
        world.camera.position.x += .03F;
        view.camera_moved();
        view.draw(world.camera, frame);
    }
    require(view.upscaling_status().resets == resets, "Continuous camera motion must retain FSR reprojection history.");
    view.resize(197U, 133U);
    view.draw(world.camera, frame);
    require(view.upscaling_status().resets == resets + 1U && view.capture().size() == 197U * 133U * 4U,
            "Odd-size resize must replace reconstruction resources and reset history exactly once.");
    auto const reflection_resets = view.upscaling_status().resets;
    world.camera.reflected_y = true;
    view.draw(world.camera, frame);
    require(view.upscaling_status().resets == reflection_resets + 1U,
            "Changing camera film reflection must reset FSR history exactly once.");
    view.draw(world.camera, frame);
    require(view.upscaling_status().resets == reflection_resets + 1U, "A stable reflected camera must retain its FSR history.");
    world.camera.far_distance_m = 0.0F;
    view.draw(world.camera, frame);
    require(view.upscaling_status().effective_quality == 2U, "Infinite forward-Z projection must remain supported.");

    // Presentation inputs remain available at native resolution without FSR
    // upscaling. TAA jitter is forwarded in the provider's pixel convention.
    frame.fsr_quality = 0U;
    frame.frame_generation = true;
    view.draw(world.camera, frame, renderer::FrameExecution::Wait, &world.sections.front().bounds);
    auto const generated = view.frame_generation_inputs();
    require(generated && generated->depth && generated->motion && generated->render_width == 197U && generated->display_width == 197U &&
                !generated->depth_inverted && generated->depth_infinite,
            "Native-resolution frame generation needs real forward-Z depth and motion resources.");
    require(generated->camera_up[1] == -1.F && generated->camera_right[0] == 1.F && generated->camera_forward[2] == 1.F,
            "Frame generation must receive the actual reflected film up direction without changing right or forward.");
    world.camera.reflected_y = false;
    view.draw(world.camera, frame);
    require(view.frame_generation_inputs()->reset && view.frame_generation_inputs()->camera_up[1] == 1.F,
            "Native-resolution presentation inputs must reset when reflected film orientation changes.");
    view.draw(world.camera, frame);
    require(!view.frame_generation_inputs()->reset, "Stable presentation inputs must not keep resetting after a reflection change.");
    require(view.hudless_texture().resource && view.overlay_texture().resource,
            "Frame generation must separate scene color from viewport overlays.");
    auto const overlay = device.read_rgba(*view.overlay_texture().resource, renderer::PreviewTexture::state);
    require(std::ranges::any_of(overlay | std::views::drop(3U) | std::views::stride(4U), [](auto alpha) { return alpha == 0; }),
            "The viewport overlay must retain a transparent background.");
    frame.fsr_quality = 2U;
    frame.temporal_antialiasing = false;
    view.draw(world.camera, frame);
    require(view.frame_generation_inputs()->render_width < 197U,
            "Frame generation must consume the actual reduced rendering resolution when upscaling resumes.");
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.far_distance_m = 250.0F;
    view.draw(world.camera, frame);
    require(view.frame_plan().reconstruction.fallback == renderer::FrameFallback::OrthographicUpscaling &&
                view.upscaling_status().effective_quality == 0U && !view.frame_generation_inputs(),
            "Unsupported projection must report a full-resolution fallback and disable incompatible presentation inputs.");
    for (unsigned primary = 0; primary < 3; ++primary) {
        frame.primary_visibility = primary == 2   ? tajs::scene::PrimaryVisibility::SoftwareRay
                                   : primary == 1 ? tajs::scene::PrimaryVisibility::VisibilityBuffer
                                                  : tajs::scene::PrimaryVisibility::Raster;
        for (auto projection : {scene::CameraProjection::Perspective, scene::CameraProjection::Orthographic}) {
            world.camera.projection_kind = projection;
            for (auto output : {renderer::Output::Lighting, renderer::Output::Normals, renderer::Output::PathReference}) {
                frame.output = output;
                for (bool path : {false, true}) {
                    if (output != renderer::Output::Lighting && path)
                        continue;
                    frame.path_transport = path;
                    frame.reference_bounces = 1;
                    frame.reference_samples = 1;
                    view.draw(world.camera, frame);
                    auto const& plan = view.frame_plan();
                    auto const  reason = output != renderer::Output::Lighting ? renderer::FrameFallback::NativeOutput
                                         : path                               ? renderer::FrameFallback::ProgressiveUpscaling
                                         : projection == scene::CameraProjection::Perspective
                                             ? renderer::FrameFallback::None
                                             : renderer::FrameFallback::OrthographicUpscaling;
                    bool const  enabled = reason == renderer::FrameFallback::None;
                    require(plan.reconstruction.fallback == reason && plan.generation_fallback == reason &&
                                view.frame_generation_inputs().has_value() == enabled &&
                                view.upscaling_status().effective_quality == (enabled ? 2U : 0U),
                            "Hardware FSR bypass or presentation inputs disagree with the requested camera and transport.");
                    std::wcout << L"Primary " << renderer::provider_label(plan.primary.effective) << L" output "
                               << renderer::provider_label(plan.output_producer.effective) << L" perspective "
                               << (projection == scene::CameraProjection::Perspective) << L" FSR 2 -> "
                               << view.upscaling_status().effective_quality << L" generation inputs requested -> "
                               << plan.effective.frame_generation << L" " << renderer::fallback_label(reason) << L'\n';
                }
            }
        }
    }
    device.wait_idle();
    std::cout << "FSR " << initial.provider
              << ": HDR reconstruction, history, resize, reflected film, infinite depth and native/upscaled presentation inputs passed.\n";
}
} // namespace

TEST(RendererFsrUpscalingGpu, Contracts) {
    if (!graphics::FsrApi::instance().available()) {
        GTEST_SKIP() << graphics::FsrApi::instance().error();
    }
    auto             validation = tajs::test::validation(graphics::ValidationMode::Api);
    graphics::Device device(validation);
    verify(device, tajs::test::shader_assets());
}

// This control measures the actual unsupported route. It never dispatches an
// upscaler on a partial image and does not require the optional FSR provider.
TEST(RendererFsrUpscalingGpu, RasterPathPresentationFallback) {
    constexpr unsigned    width = 288, height = 192;
    constexpr std::size_t center = (height / 2 * width + width / 2) * 4;
    graphics::Device      device(test::validation());
    renderer::Renderer    view(device, test::shader_assets());
    view.resize(width, height);
    auto world = test::world();
    world.camera.position = {0, 0, -4.5F};
    world.camera.vertical_fov_degrees = 90.F;
    auto edge = test::section(1);
    test::set_scale(edge, {1.75F, 1.75F, 1.F});
    edge.material.unlit = true;
    edge.material.base_color = {1.F, .125F, 0.F};
    edge.material.emission = {1.F, .125F, 0.F};
    world.sections.push_back(edge);
    test::publish(view, world, true);

    renderer::FrameOptions frame;
    frame.path_transport = true;
    frame.reference_bounces = 8;
    frame.reference_samples = 1;
    frame.ambient_occlusion = false;
    std::array<std::vector<float>, 2> native;
    for (unsigned quality : {0U, 2U}) {
        SCOPED_TRACE(quality);
        frame.fsr_quality = quality;
        view.reset_surface_history();
        for (unsigned pose = 0; pose < native.size(); ++pose) {
            SCOPED_TRACE(pose);
            auto eye = world.camera;
            if (pose) {
                eye.position.x = .125F; // 3 px at the front face.
                view.camera_moved();
            }

            // Queued executes exactly one interleaved phase. A blocking draw
            // would drain the entire sample and hide the presentation gap.
            view.draw(eye, frame, renderer::FrameExecution::Queued);
            device.wait_idle();
            view.collect_diagnostics();
            auto const first = view.latest_completed_frame();
            ASSERT_TRUE(first);
            ASSERT_EQ(first->path_phase, 0U);
            ASSERT_GT(first->path_phase_count, 1U);
            ASSERT_EQ(first->path_samples_total, 0U);
            ASSERT_LT(first->workload.pixel_samples, width * height);
            auto const& plan = first->plan;
            ASSERT_TRUE(plan.path_uses_surface());
            ASSERT_FALSE(plan.executes(renderer::Stage::Upscaling));
            EXPECT_FALSE(plan.executes(renderer::Stage::Composition));
            EXPECT_FALSE(plan.executes(renderer::Stage::Reconstruction));
            EXPECT_FALSE(view.frame_generation_inputs());
            EXPECT_EQ(view.upscaling_status().effective_quality, 0U);
            if (quality) {
                EXPECT_EQ(plan.reconstruction.fallback, renderer::FrameFallback::ProgressiveUpscaling);
                EXPECT_FALSE(view.upscaling_status().unavailable_reason.empty());
            }

            auto const preview = view.capture();
            auto const early = view.capture_linear(renderer::Output::MotionVectors);
            ASSERT_EQ(early.pixels.size(), 4U * width * height);
            EXPECT_EQ(early.pixels[center + 3], pose ? 1.F : 0.F);
            float const initial_motion = early.pixels[center] * width;
            EXPECT_NEAR(initial_motion, pose ? 3.F : 0.F, .01F);

            view.draw(eye, frame);
            auto const submissions = view.diagnostics_history(first->frame_id - 1);
            ASSERT_EQ(submissions.size(), first->path_phase_count);
            std::uint64_t traced = 0;
            double        gpu_ms = 0;
            bool          measured = true;
            for (auto const& submission : submissions) {
                traced += submission->workload.pixel_samples;
                measured &= submission->timings.measured(renderer::Stage::Reference);
                gpu_ms += submission->timings.stage(renderer::Stage::Reference);
            }
            ASSERT_EQ(traced, width * height);
            ASSERT_EQ(view.path_samples(), 1U);
            auto const complete = view.capture();
            ASSERT_EQ(preview.size(), 4U * width * height);
            ASSERT_EQ(complete.size(), preview.size());
            double   preview_error = 0;
            unsigned changed = 0;
            for (std::size_t p = 0; p < complete.size(); p += 4) {
                unsigned error = 0;
                for (unsigned channel = 0; channel < 3; ++channel)
                    error += static_cast<unsigned>(std::abs(int(complete[p + channel]) - int(preview[p + channel])));
                preview_error += error;
                changed += error != 0;
            }
            EXPECT_GT(changed, 0U);
            auto const final_motion = view.capture_linear(renderer::Output::MotionVectors);
            ASSERT_EQ(final_motion.pixels.size(), early.pixels.size());
            float const last_motion = final_motion.pixels[center] * width;
            // Each raster surface submission advances its own previous pose.
            // By completion the pan is gone. Using this late guide to reproject
            // the prior complete path image would silently lose three pixels.
            EXPECT_NEAR(last_motion, 0.F, .01F);
            auto const color = view.capture_linear();
            ASSERT_EQ(color.pixels.size(), 4U * width * height);
            if (!quality)
                native[pose] = color.pixels;
            EXPECT_TRUE(native[pose] == color.pixels);
            auto const memory = device.gpu_memory_snapshot().subsystem(graphics::MemorySubsystem::Reconstruction);
            std::cout << "Raster path FSR requested=" << quality << " effective=0 pose=" << pose
                      << " first-phase pixels=" << first->workload.pixel_samples << "/" << traced << " phases=" << submissions.size()
                      << " preview changed pixels=" << changed << " preview RGB8 MAE=" << preview_error / (3. * width * height)
                      << " complete native exact=" << (native[pose] == color.pixels) << " first/last motion px=" << initial_motion << "/"
                      << last_motion << " reconstruction bytes=" << memory.allocated_bytes << " reference GPU ms=";
            if (measured)
                std::cout << gpu_ms;
            else
                std::cout << "unavailable";
            std::cout << '\n';
            view.draw(eye, frame);
            EXPECT_FALSE(view.frame_plan().executes(renderer::Stage::Reference));
            EXPECT_TRUE(view.capture_linear().pixels == color.pixels);
        }
    }
    EXPECT_FALSE(native[0] == native[1]);
}
