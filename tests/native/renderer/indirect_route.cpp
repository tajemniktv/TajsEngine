#include "tests/support/graphics.h"
#include "tests/support/lighting_route.h"

#include "engine/graphics/diagnostics/options.h"
#include "engine/renderer/diagnostics/completed_frame.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <format>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
using namespace tajs;
using namespace renderer;

constexpr unsigned width = 96, height = 64;
constexpr unsigned poses = static_cast<unsigned>(test::route::travel.size());
using Sequence = std::array<platform::LinearImage, poses>;

struct Comparison {
    double              signed_sum = 0, absolute_sum = 0, total = 0;
    double              discontinuity = 0, changed_error = 0;
    unsigned            changed = 0;
    std::vector<double> previous;
    SurfaceIdImage      previous_ids;

    void observe(platform::LinearImage const& image, platform::LinearImage const& truth, SurfaceIdImage ids) {
        ASSERT_EQ(image.pixels.size(), width * height * 4U);
        ASSERT_EQ(image.pixels.size(), truth.pixels.size());
        ASSERT_EQ(ids.pixels.size(), width * height);
        std::vector<double> residual(image.pixels.size());
        for (std::size_t pixel = 0; pixel < ids.pixels.size(); ++pixel) {
            // Fixed pixel residual changes compare against the true change
            // along the same route. A changed owner marks a visibility edge.
            bool const edge = !previous.empty() && ids.pixels[pixel] != previous_ids.pixels[pixel];
            changed += edge;
            for (unsigned c = 0; c < 3; ++c) {
                auto         i = pixel * 4 + c;
                double const difference = double(image.pixels[i]) - truth.pixels[i];
                ASSERT_TRUE(std::isfinite(difference)) << i;
                absolute_sum += std::abs(difference);
                signed_sum += difference;
                total += std::abs(truth.pixels[i]);
                residual[i] = difference;
                if (!previous.empty()) {
                    discontinuity += std::abs(difference - previous[i]);
                }
                if (edge) {
                    changed_error += std::abs(difference);
                }
            }
        }
        previous = std::move(residual);
        previous_ids = std::move(ids);
    }
};

enum class Mode { Environment, Screen, Low, High, MixedGeometry, Deferred, NoAo, Unavailable, Specular };
struct Case {
    Mode        mode;
    char const* name;
    bool        counters = false;
};

FrameOptions options(Mode mode) {
    FrameOptions frame;
    bool const   low =
        mode == Mode::Low || mode == Mode::MixedGeometry || mode == Mode::Deferred || mode == Mode::NoAo || mode == Mode::Unavailable;
    frame.technique = Technique::Filtered;
    frame.ambient_occlusion = mode != Mode::NoAo;
    frame.capture_guides = true;
    frame.gpu_occlusion_culling = true;
    frame.mesh_cluster_culling = true;
    frame.mesh_page_budget_kib = low ? 24U : 2048U;
    frame.static_mesh_lod_error_pixels = .002F;
    // Compare indirect budgets with identical direct-light coverage. Exercise
    // missing map faces independently, both with and without a ray scene.
    frame.shadow_update_budget = mode == Mode::Deferred || mode == Mode::Unavailable ? 2U : 16U;
    frame.directional_shadow_pages = true;
    frame.diffuse_indirect = mode == Mode::Specular      ? scene::DiffuseIndirect::Off
                             : mode == Mode::Environment ? scene::DiffuseIndirect::Environment
                             : mode == Mode::Screen      ? scene::DiffuseIndirect::ScreenSpace
                                                         : scene::DiffuseIndirect::Probes;
    frame.probe_updates_per_frame = low ? 32U : 512U;
    frame.probe_spacing = 1.5F;
    frame.probe_radius = 12.F;
    frame.indirect_ray_budget = low ? 4096U : 49152U;
    frame.specular_indirect = mode == Mode::Environment ? scene::SpecularIndirect::Environment
                              : mode == Mode::Screen    ? scene::SpecularIndirect::ScreenSpace
                                                        : scene::SpecularIndirect::RayTraced;
    return frame;
}

Sequence reference(graphics::Device& device, scene::RenderWorldSnapshot world, bool outside) {
    Renderer viewer(device, test::shader_assets());
    viewer.resize(width, height);
    Sequence truth;
    auto     frame = options(Mode::Low);
    frame.output = Output::PathReference;
    frame.reference_bounces = 3;
    frame.reference_samples_per_frame = 32.F;
    frame.reference_samples = 32;
    frame.mesh_light_sampling = true;
    auto const capture = [&](unsigned pose) {
        viewer.draw(world.camera, frame);
        auto const& plan = viewer.frame_plan();
        test::require(plan.available() && plan.integrates_paths() && !plan.path_uses_surface() &&
                          viewer.path_samples() == frame.reference_samples && !viewer.mesh_lods().paging.pages &&
                          !plan.effective.indirect_ray_budget && !plan.effective.shadow_update_budget,
                      "The independent route needs complete source geometry, camera rays and a fresh sample sequence");
        auto image = viewer.capture_linear(frame.output);
        // This fixture peaks below 4. A corrupt reference produced isolated
        // values above 1e18, making every provider appear to fail together.
        for (std::size_t j = 0; j < image.pixels.size(); ++j) {
            if (j % 4 != 3 && !(image.pixels[j] >= 0.F && image.pixels[j] < 10.F))
                throw std::runtime_error(std::format("Path Reference outside={} pose={} bounces={} pixel=({}, {}) channel={} radiance={}",
                                                     outside, pose, frame.reference_bounces, j / 4 % width, j / 4 / width, j % 4,
                                                     image.pixels[j]));
        }
        return image;
    };
    for (unsigned i = 0; i < poses; ++i) {
        test::route::pose(world, outside, i);
        static_cast<void>(test::publish(viewer, world, true));
        truth[i] = capture(i);
    }
    if (outside) {
        // A shorter path exposed different bad pixels on the last pose.
        frame.reference_bounces = 2;
        capture(poses - 1);
    }
    return truth;
}

void replay(graphics::Device& device, scene::RenderWorldSnapshot world, bool outside, Case trial, Sequence const& truth, Sequence& low,
            Sequence& high) {
    SCOPED_TRACE(trial.name);
    SCOPED_TRACE(outside);
    auto const before = graphics::graphics_diagnostics_options();
    struct Restore {
        graphics::GraphicsDiagnosticsOptions saved;
        ~Restore() { graphics::configure_graphics_diagnostics(saved); }
    } restore{before};
    auto changed = before;
    changed.ray_counters = trial.counters;
    graphics::configure_graphics_diagnostics(changed);
    Renderer viewer(device, test::shader_assets());
    viewer.resize(width, height);
    auto const mode = trial.mode;
    auto       frame = options(mode);
    // Compare lighting budgets on the same surface for camera, maps and rays.
    // Keep the default fixed readers as a separate TajsGeometry measurement.
    frame.match_camera_geometry = mode == Mode::Low || mode == Mode::High || mode == Mode::NoAo;
    auto const    scene_name = outside ? "exterior" : "interior";
    Comparison    errors;
    double        gpu_ms = 0, record_ms = 0, publish_ms = 0, wait_ms = 0;
    std::uint64_t pages = 0, requested = 0, changed_pages = 0, staging = 0, peak = 0;
    unsigned      shadow = 0, deferred = 0, missing = 0, invalid = 0, probes = 0, slots = 0, issued = 0, candidates = 0;
    for (unsigned i = 0; i < poses; ++i) {
        SCOPED_TRACE(i);
        test::route::pose(world, outside, i);
        auto const begin = std::chrono::steady_clock::now();
        static_cast<void>(test::publish(viewer, world, mode != Mode::Unavailable));
        auto const prepared = std::chrono::steady_clock::now();
        viewer.draw(world.camera, frame);
        auto const end = std::chrono::steady_clock::now();
        auto const completed = viewer.latest_completed_frame();
        ASSERT_TRUE(completed && completed->frame_id == viewer.last_recorded_frame_id());
        auto const& plan = completed->plan;
        auto const  memory = device.gpu_memory_snapshot();
        SCOPED_TRACE(std::format("ray_scene={} local usage/budget={}/{} bytes (measured={}) denials={} pages={}/{}",
                                 static_cast<unsigned>(plan.capabilities.ray_scene), memory.local ? memory.local->current.usage_bytes : 0,
                                 memory.local ? memory.local->current.budget_bytes : 0, memory.local.has_value(), memory.admission.denials,
                                 viewer.mesh_lods().paging.resident, viewer.mesh_lods().paging.requested));
        ASSERT_TRUE(plan.available());
        EXPECT_EQ(plan.primary.effective, FrameProvider::HardwareRaster);
        EXPECT_TRUE(plan.effective.visibility_buffer());
        auto const& gi = plan.indirect;
        EXPECT_LE(gi.probe_queries + gi.reflection_slots, frame.indirect_ray_budget);
        // A fallback invalidates the comparison, even if it happens to
        // match the other route's pixels. Stop before saving that control.
        if (mode != Mode::Unavailable) {
            ASSERT_EQ(plan.diffuse.fallback, FrameFallback::None) << std::wstring(fallback_label(plan.diffuse.fallback));
            ASSERT_EQ(plan.specular.fallback, FrameFallback::None) << std::wstring(fallback_label(plan.specular.fallback));
        }
        if (mode == Mode::Screen) {
            ASSERT_EQ(plan.diffuse.effective, FrameProvider::ScreenSpaceDiffuse);
            ASSERT_EQ(plan.specular.effective, FrameProvider::ScreenSpaceReflections);
        }
        if (mode == Mode::Specular) {
            ASSERT_EQ(plan.specular.effective, FrameProvider::RayTracedReflections);
            EXPECT_FALSE(plan.uses_probes || plan.effective.uses_screen_diffuse() || plan.executes(Stage::Probes));
            EXPECT_EQ(gi.probe_queries, 0U);
        }
        if (mode == Mode::Unavailable) {
            EXPECT_EQ(plan.diffuse.fallback, FrameFallback::RaySceneUnavailable);
            EXPECT_EQ(plan.specular.fallback, FrameFallback::RaySceneUnavailable);
            EXPECT_EQ(plan.visibility.fallback, FrameFallback::None);
            EXPECT_EQ(plan.visibility.effective, FrameProvider::FilteredShadows);
            EXPECT_EQ(gi.probe_queries + gi.reflection_slots, 0U);
        }
        if (mode == Mode::High || mode == Mode::Low || mode == Mode::Deferred || mode == Mode::NoAo || mode == Mode::MixedGeometry) {
            ASSERT_EQ(plan.diffuse.effective, FrameProvider::DiffuseProbes);
            ASSERT_EQ(plan.specular.effective, FrameProvider::RayTracedReflections);
            EXPECT_EQ(plan.visibility.effective, FrameProvider::FilteredShadows);
            EXPECT_FALSE(plan.executes(Stage::Occlusion));
            EXPECT_EQ(plan.effective.specular_indirect, scene::SpecularIndirect::RayTraced);
        }
        auto const& gpu = completed->gpu;
        ASSERT_TRUE(gpu.status == diagnostics::Status::Valid && gpu.frequency && gpu.ticks.size() == stages.size() + 1U);
        gpu_ms += 1000. * static_cast<double>(gpu.ticks.back() - gpu.ticks.front()) / static_cast<double>(gpu.frequency);
        publish_ms += std::chrono::duration<double, std::milli>(prepared - begin).count();
        wait_ms += std::chrono::duration<double, std::milli>(end - prepared).count();
        record_ms += double(completed->record_end_ns - completed->record_begin_ns) / 1e6;
        peak = std::max(peak, memory.total.allocated_bytes);
        auto const& page = viewer.mesh_lods().paging;
        if (frame.match_camera_geometry || mode == Mode::MixedGeometry) {
            auto const& demand = viewer.mesh_lods().demand;
            ASSERT_TRUE(demand);
            auto const fixed = mode == Mode::MixedGeometry ? GeometryQuality::ExactSource : GeometryQuality::MatchedCamera;
            EXPECT_EQ(demand->shadows.quality, fixed);
            EXPECT_EQ(demand->rays.quality, fixed);
        }
        pages += page.resident;
        requested += page.requested;
        EXPECT_EQ(completed->workload.detail_pages.staging_bytes, page.staging_bytes);
        EXPECT_EQ(viewer.mesh_page_uploads().size(), page.uploads);
        changed_pages += i ? page.loads : 0U;
        staging += page.staging_bytes;
        shadow += plan.shadow_work.selected_views;
        deferred += plan.shadow_work.deferred_views;
        missing += plan.shadow_work.missing_views;
        probes += gi.probe_updates;
        slots += gi.reflection_slots;
        if (trial.counters) {
            ASSERT_TRUE(gi.reflection_queries && gi.reflection_requests && !completed->ray_counters.overflow);
            EXPECT_LE(*gi.reflection_queries, gi.reflection_slots);
            candidates += *gi.reflection_requests;
            issued += *gi.reflection_queries;
        }
        auto image = viewer.capture_linear();
        auto ids = viewer.capture_surface_ids();
        ASSERT_EQ(std::ranges::count(ids.pixels, scene::EntityId{3}), 0);
        EXPECT_EQ(std::ranges::count(ids.pixels, scene::EntityId{2}) > 0, i != 2 && i != 3);
        auto const motion = viewer.capture_linear(Output::MotionVectors);
        for (std::size_t p = 0; p < ids.pixels.size(); ++p) {
            invalid += ids.pixels[p] != 0 && motion.pixels[4 * p + 3] == 0;
        }
        errors.observe(image, truth[i], std::move(ids));
        if (trial.counters || mode == Mode::NoAo) {
            auto const& control = mode == Mode::High ? high[i] : low[i];
            test::require_close_images(
                image, control, 3, [](float a, float b) { return .00002F * std::max({1.F, std::abs(a), std::abs(b)}); },
                "AO eligibility and diagnostics must preserve coordinated lighting");
        } else if (mode == Mode::Low || mode == Mode::High) {
            (mode == Mode::Low ? low[i] : high[i]) = std::move(image);
        }
    }
    EXPECT_GT(requested, 0U);
    EXPECT_GT(errors.changed, 0U);
    EXPECT_GT(errors.total, 0.);
    EXPECT_GT(invalid, 0U);
    if (mode == Mode::Low || mode == Mode::NoAo || mode == Mode::MixedGeometry) {
        EXPECT_LT(pages, requested);
        EXPECT_EQ(missing, 0U);
        EXPECT_EQ(deferred, 0U);
    }
    if (mode == Mode::Deferred || mode == Mode::Unavailable) {
        EXPECT_LT(pages, requested);
        EXPECT_GT(deferred, 0U);
        EXPECT_EQ(missing, deferred);
    }
    if (mode == Mode::High) {
        EXPECT_EQ(pages, requested);
        EXPECT_EQ(missing, 0U);
        if (outside) {
            EXPECT_GT(changed_pages, 0U);
        }
    }
    if (trial.counters) {
        EXPECT_GT(issued, 0U);
        std::cout << std::format("integrated {} {} instrumented candidates={} issued={} probe_rays={}\n", scene_name, trial.name,
                                 candidates, issued, probes * probe_ray_count);
        return;
    }
    constexpr double values = width * height * 3;
    // Scene-linear bounds for this fixture and fixed reference sequence.
    // The cheaper route trades more residual for reduced refresh work.
    if (mode == Mode::High || mode == Mode::Low) {
        double const limit = outside ? (mode == Mode::High ? .030 : .040) : (mode == Mode::High ? .020 : .025);
        EXPECT_LT(errors.absolute_sum / (poses * values), limit);
        EXPECT_LT(errors.discontinuity / ((poses - 1) * values), outside ? .035 : .022);
        EXPECT_LT(errors.changed_error / (3. * std::max(1U, errors.changed)), outside ? .045 : .026);
    }
    std::cout << std::format("integrated {} {} MAE={:.6f} bias={:.6f} delta_MAE={:.6f} changed_MAE={:.6f} changed={} "
                             "gpu_mean_ms={:.4f} publish_ms={:.4f} record_ms={:.4f} draw_wait_ms={:.4f} sampled_peak_B={} "
                             "resident_sum={}/{} additional_loads={} page_staging_B={} selected={} deferred={} missing={} "
                             "probe_updates={} reflection_slots={} invalid_motion={}\n",
                             scene_name, trial.name, errors.absolute_sum / (poses * values), errors.signed_sum / (poses * values),
                             errors.discontinuity / ((poses - 1) * values), errors.changed_error / (3. * std::max(1U, errors.changed)),
                             errors.changed, gpu_ms / poses, publish_ms / poses, record_ms / poses, wait_ms / poses, peak, pages, requested,
                             changed_pages, staging, shadow, deferred, missing, probes, slots, invalid);
}

TEST(RendererIndirectRouteGpu, IndirectProvidersAndCoverage) {
    graphics::Device device(test::validation());
    if (!device.timestamp_frequency() || !graphics::graphics_diagnostics_options().gpu_timestamps) {
        GTEST_SKIP() << "Direct queue GPU timestamps unavailable.";
    }
    constexpr Case cases[] = {{Mode::Environment, "environment"},
                              {Mode::Screen, "screen"},
                              {Mode::Low, "low-matched"},
                              {Mode::High, "high-matched"},
                              {Mode::MixedGeometry, "low-mixed-geometry"},
                              {Mode::NoAo, "low-no-ao"},
                              {Mode::Deferred, "low-deferred-shadows"},
                              {Mode::Unavailable, "unavailable"},
                              {Mode::Specular, "specular-only"},
                              {Mode::Low, "low-matched", true},
                              {Mode::High, "high-matched", true}};
    for (bool outside : {false, true}) {
        auto const world = test::route::make_world(outside);
        auto const truth = reference(device, world, outside);
        Sequence   low, high;
        for (auto trial : cases) {
            ASSERT_NO_FATAL_FAILURE(replay(device, world, outside, trial, truth, low, high));
        }
    }
}
} // namespace
