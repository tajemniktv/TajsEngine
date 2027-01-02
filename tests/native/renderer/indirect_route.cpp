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
#include <numbers>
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

enum class Mode { Environment, Screen, Low, High, MixedGeometry, ExactIndexed, RecoveredGeometry, Deferred, NoAo, Unavailable, Specular };
struct Case {
    Mode        mode;
    char const* name;
    bool        counters = false;
};

FrameOptions options(Mode mode) {
    FrameOptions frame;
    bool const   low = mode == Mode::Low || mode == Mode::MixedGeometry || mode == Mode::ExactIndexed || mode == Mode::RecoveredGeometry ||
                       mode == Mode::Deferred || mode == Mode::NoAo || mode == Mode::Unavailable;
    frame.technique = Technique::Filtered;
    frame.ambient_occlusion = mode != Mode::NoAo;
    frame.capture_guides = true;
    frame.gpu_occlusion_culling = true;
    frame.mesh_cluster_culling = true;
    frame.mesh_page_budget_kib = low ? 24U : 2048U;
    frame.static_mesh_lod_error_pixels = .002F;
    if (mode == Mode::ExactIndexed) {
        frame.mesh_cluster_culling = false;
        frame.mesh_page_budget_kib = 0;
        frame.static_mesh_lod_error_pixels = 0;
    }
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
            Sequence& high, Sequence& indexed) {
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
    // Keep the same reduced camera in both comparison arms. The normal
    // recovery policy gets its own run against the exact indexed control.
    frame.match_camera_geometry = mode == Mode::Low || mode == Mode::High || mode == Mode::NoAo;
    if (frame.match_camera_geometry || mode == Mode::MixedGeometry)
        frame.recover_mesh_detail = false;
    auto const    scene_name = outside ? "exterior" : "interior";
    Comparison    errors;
    double        gpu_ms = 0, record_ms = 0, publish_ms = 0, wait_ms = 0;
    std::uint64_t pages = 0, requested = 0, changed_pages = 0, staging = 0, peak = 0;
    std::uint64_t unmet = 0, recovered_placements = 0, recovery_bytes = 0;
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
        if (mode == Mode::High || mode == Mode::Low || mode == Mode::Deferred || mode == Mode::NoAo || mode == Mode::MixedGeometry ||
            mode == Mode::RecoveredGeometry || mode == Mode::ExactIndexed) {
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
        if (frame.match_camera_geometry || mode == Mode::MixedGeometry || mode == Mode::RecoveredGeometry) {
            auto const& demand = viewer.mesh_lods().demand;
            ASSERT_TRUE(demand);
            auto const fixed = frame.match_camera_geometry ? GeometryQuality::MatchedCamera : GeometryQuality::ExactSource;
            EXPECT_EQ(demand->provider, GeometryProvider::FixedPages);
            EXPECT_EQ(demand->shadows.quality, fixed);
            EXPECT_EQ(demand->rays.quality, fixed);
            EXPECT_EQ(page.routing.total(), world.sections.size());
            if (mode != Mode::High) {
                bool const recovered = mode == Mode::RecoveredGeometry;
                EXPECT_EQ(page.fallback, MeshPageFallback::DetailBudget);
                EXPECT_FALSE(page.fully_resident);
                EXPECT_GT(page.over_budget, 0U);
                EXPECT_EQ(page.routing.recovered, recovered ? 1U : 0U);
                EXPECT_EQ(page.routing.paged, recovered ? 0U : 1U);
                EXPECT_EQ(page.recovery_growth_bytes, 0U);
                EXPECT_EQ(page.unmet_pages == 0, recovered);
                EXPECT_EQ(page.resident == 0, recovered);
            }
        }
        pages += page.resident;
        requested += page.requested;
        unmet += page.unmet_pages;
        recovered_placements += page.routing.recovered;
        recovery_bytes += page.recovery_growth_bytes;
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
        } else if (mode == Mode::ExactIndexed) {
            indexed[i] = std::move(image);
        } else if (mode == Mode::RecoveredGeometry) {
            test::require_close_images(
                image, indexed[i], 3, [](float a, float b) { return .00002F * std::max({1.F, std::abs(a), std::abs(b)}); },
                "Exact recovery must preserve indexed lighting on every pose");
        } else if (mode == Mode::Low || mode == Mode::High) {
            (mode == Mode::Low ? low[i] : high[i]) = std::move(image);
        }
    }
    EXPECT_EQ(requested == 0, mode == Mode::ExactIndexed);
    EXPECT_GT(errors.changed, 0U);
    EXPECT_GT(errors.total, 0.);
    EXPECT_GT(invalid, 0U);
    if (mode == Mode::Low || mode == Mode::NoAo || mode == Mode::MixedGeometry || mode == Mode::RecoveredGeometry) {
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
    if (mode == Mode::High || mode == Mode::Low || mode == Mode::MixedGeometry || mode == Mode::RecoveredGeometry ||
        mode == Mode::ExactIndexed) {
        double const limit = outside ? (mode == Mode::High ? .030 : .040) : (mode == Mode::High ? .020 : .025);
        EXPECT_LT(errors.absolute_sum / (poses * values), limit);
        EXPECT_LT(errors.discontinuity / ((poses - 1) * values), outside ? .035 : .022);
        EXPECT_LT(errors.changed_error / (3. * std::max(1U, errors.changed)), outside ? .045 : .026);
    }
    std::cout << std::format("integrated {} {} MAE={:.6f} bias={:.6f} delta_MAE={:.6f} changed_MAE={:.6f} changed={} "
                             "gpu_mean_ms={:.4f} publish_ms={:.4f} record_ms={:.4f} draw_wait_ms={:.4f} sampled_peak_B={} "
                             "resident_sum={}/{} additional_loads={} page_staging_B={} selected={} deferred={} missing={} "
                             "unmet={} recovered={} recovery_growth_B={} "
                             "probe_updates={} reflection_slots={} invalid_motion={}\n",
                             scene_name, trial.name, errors.absolute_sum / (poses * values), errors.signed_sum / (poses * values),
                             errors.discontinuity / ((poses - 1) * values), errors.changed_error / (3. * std::max(1U, errors.changed)),
                             errors.changed, gpu_ms / poses, publish_ms / poses, record_ms / poses, wait_ms / poses, peak, pages, requested,
                             changed_pages, staging, shadow, deferred, missing, unmet, recovered_placements, recovery_bytes, probes, slots,
                             invalid);
}

// Evaluate the source panel's piecewise planar height directly at the
// measured receiver. A coarse receiver can sit behind its own exact caster.
double source_panel_z(double x, double y) {
    double const u = (x + 8.) * 3., v = (y + 4.) * 6.;
    double const i = std::floor(u), j = std::floor(v);
    auto const   z = [](double a, double b) { return .08 * std::sin(a / 4.) * std::cos(b / 3.); };
    double const a = u - i, b = v - j;
    if (a + b <= 1.) {
        return (1. - a - b) * z(i, j) + a * z(i + 1., j) + b * z(i, j + 1.);
    }
    return (a + b - 1.) * z(i + 1., j + 1.) + (1. - a) * z(i, j + 1.) + (1. - b) * z(i + 1., j);
}

struct ReceiverProbe {
    bool                  outside;
    unsigned              pose;
    ShadowReceiverRequest request;
};

struct CameraCut {
    float    target;
    unsigned kib;
};

// Neither spotlight segment from the exact panel hits a box. The fixed
// camera control can still put the receiver behind that panel. Report
// any residual separately from the primary directional light.
void compare_local_receiver(Renderer& view, scene::RenderWorldSnapshot const& world, FrameOptions frame, unsigned light,
                            auto const& at_depth) {
    frame.shadow_receiver->light = light;
    bool const pressure = frame.mesh_page_budget_kib == 24U;
    for (bool recover : {true, false}) {
        if (!recover && !pressure)
            continue;
        frame.recover_mesh_detail = recover;
        for (auto technique : {Technique::Filtered, Technique::RayTraced}) {
            frame.technique = technique;
            auto const label =
                std::format("light={} gpu={} px={} kib={} recover={} technique={}", world.lights.at(light).entity, frame.gpu_geometry,
                            frame.static_mesh_lod_error_pixels, frame.mesh_page_budget_kib, recover, int(technique));
            SCOPED_TRACE(label);
            view.draw(world.camera, frame);
            auto const& page = view.mesh_lods().paging;
            EXPECT_EQ(page.routing.recovered, pressure && recover ? 1U : 0U);
            EXPECT_EQ(page.unmet_pages == 0U, recover);
            auto const result = view.shadow_receiver(*frame.shadow_receiver);
            ASSERT_TRUE(result && result->receiver);
            EXPECT_EQ(result->receiver->entity, 1U);
            EXPECT_EQ(result->light_entity, world.lights.at(light).entity);
            bool const ray = technique == Technique::RayTraced;
            ASSERT_EQ(result->source, ray ? ReceiverSource::Ray : ReceiverSource::Map);
            auto const& sample = result->sample;
            auto const  pos = sample.position_m;
            auto const source = view.project_source(result->publication, world.sections.front().surface_key(), at_depth(-.1), at_depth(.1));
            ASSERT_EQ(source.status, ProjectionStatus::Unique);
            auto const anchor = source.position_m;
            EXPECT_NEAR(anchor.z, source_panel_z(anchor.x, anchor.y), .00001);
            auto const exact =
                view.trace_shadow_segment({anchor.x, anchor.y, anchor.z - .0001F}, world.lights.at(light).position, result->publication);
            EXPECT_EQ(exact.status, ShadowSegmentStatus::Clear);
            bool const projected = sample.flags & ReceiverProjected;
            std::cout << std::format("local-receiver {} z={} source_z={} visibility={} caster={} source_caster={} unmet={} projected={} "
                                     "origin_z={} region={} maximum={}\n",
                                     label, pos.z, anchor.z, sample.visibility, result->caster ? result->caster->entity : 0U, exact.entity,
                                     page.unmet_pages, projected, sample.origin_m.z, sample.region, sample.maximum_m);
            if (projected) {
                EXPECT_TRUE(includes(view.frame_plan().pass(Stage::Lighting).reads, FrameProduct::RayScene));
                EXPECT_NEAR(sample.origin_m.x - sample.bias_m.x, anchor.x, .00001);
                EXPECT_NEAR(sample.origin_m.y - sample.bias_m.y, anchor.y, .00001);
                EXPECT_NEAR(sample.origin_m.z - sample.bias_m.z, anchor.z, .00001);
            }
            if (ray) {
                auto const o = sample.origin_m, d = sample.direction;
                auto const t = sample.maximum_m;
                auto const replay = view.trace_shadow_segment(o, {o.x + t * d.x, o.y + t * d.y, o.z + t * d.z}, result->publication);
                EXPECT_EQ(replay.status, sample.visibility == 1.F ? ShadowSegmentStatus::Clear : ShadowSegmentStatus::Blocked);
                EXPECT_EQ(replay.entity, result->caster ? result->caster->entity : 0U);
                EXPECT_EQ(result->ray_result, ReceiverOcclusion::Clear);
            }
            EXPECT_FLOAT_EQ(sample.visibility, 1.F);
            // Receiver diagnostics deliberately disable the ordinary local
            // ray mask. Verify that path independently at the same light.
            auto regular = frame;
            regular.shadow_receiver.reset();
            regular.output = Output::ShadowVisibility;
            regular.debug_light = light;
            view.draw(world.camera, regular);
            EXPECT_EQ(view.frame_plan().executes(Stage::LocalShadowMask), ray);
            auto const image = view.capture_linear(regular.output);
            auto const pixel = 4U * (sample.request.y * width + sample.request.x);
            EXPECT_FLOAT_EQ(image.pixels.at(pixel), 1.F);
        }
    }
}

void check_receiver(graphics::Device& device, ReceiverProbe probe, bool gpu, CameraCut cut, scene::RayBuildSettings build = {}) {
    auto world = test::route::make_world(probe.outside);
    test::route::pose(world, probe.outside, probe.pose);
    auto const at_depth = [&](double z) {
        double const pixel_m = (z + 4.5) * std::tan(24. * std::numbers::pi / 180.) / (height * .5);
        double const x = world.camera.position.x + (probe.request.x + .5 - width * .5) * pixel_m;
        double const y = (height * .5 - probe.request.y - .5) * pixel_m;
        return DirectX::XMFLOAT3{float(x), float(y), float(z)};
    };

    auto frame = options(Mode::RecoveredGeometry);
    frame.ray_build = build;
    Renderer view(device, test::shader_assets(), {}, RendererLifetime::WaitForIdle, frame.ray_geometry_mode, build);
    view.resize(width, height);
    auto const stats = test::publish(view, world, true);
    if (!build.share_indexed_triangles) {
        ASSERT_EQ(stats.ray_atlas_update.indexed_triangles, 0U);
        ASSERT_FALSE(view.ray_build().split_triangles);
    }
    frame.gpu_geometry = gpu;
    frame.shadow_receiver = probe.request;
    frame.static_mesh_lod_error_pixels = cut.target;
    frame.mesh_page_budget_kib = cut.kib;
    bool const pressure = cut.kib == 24U;
    bool const fine = cut.target == .002F;
    for (auto technique : {Technique::Filtered, Technique::Hard, Technique::RayTraced}) {
        auto const label = std::format("outside={} pose={} gpu={} px={} KiB={} technique={}", probe.outside, probe.pose, gpu, cut.target,
                                       cut.kib, int(technique));
        SCOPED_TRACE(label);
        frame.technique = technique;
        view.draw(world.camera, frame);
        auto const& lods = view.mesh_lods();
        ASSERT_TRUE(lods.demand);
        EXPECT_EQ(lods.demand->provider, gpu ? GeometryProvider::Virtualized : GeometryProvider::FixedPages);
        EXPECT_FLOAT_EQ(lods.demand->camera.error_pixels, cut.target);
        EXPECT_EQ(lods.demand->rays.quality, GeometryQuality::ExactSource);
        auto const& page = lods.paging;
        EXPECT_EQ(page.routing.recovered, pressure ? 1U : 0U);
        EXPECT_EQ(page.fallback, pressure ? MeshPageFallback::DetailBudget : MeshPageFallback::None);
        EXPECT_EQ(page.unmet_pages, 0U);
        if (!pressure) {
            EXPECT_EQ(page.resident, page.requested);
        }

        auto const sample = view.shadow_receiver(probe.request);
        ASSERT_TRUE(sample && sample->receiver);
        EXPECT_TRUE(sample->complete_geometry);
        EXPECT_EQ(sample->receiver->entity, 1U);
        EXPECT_EQ(sample->light_entity, 90U);
        auto const&  measured = sample->sample;
        auto const   pos = measured.position_m;
        auto const   expected = at_depth(pos.z);
        double const behind = pos.z - source_panel_z(pos.x, pos.y);
        EXPECT_NEAR(pos.x, expected.x, .00001);
        EXPECT_NEAR(pos.y, expected.y, .00001);
        if (fine) {
            EXPECT_NEAR(behind, 0., .00001);
            EXPECT_FALSE(measured.flags & ProjectionAttempted);
        }
        EXPECT_FLOAT_EQ(measured.visibility, probe.outside ? 1.F : 0.F);
        bool const projected = measured.flags & ReceiverProjected;
        if (probe.outside && !gpu && cut.target == 2.F) {
            EXPECT_TRUE(projected);
        }
        auto const check_regular = [&] {
            if (cut.target != 2.F)
                return;
            // The uninstrumented variants use a different shader and may
            // specialize the mesh walk. Check the actual visibility target.
            auto regular = frame;
            regular.shadow_receiver.reset();
            regular.output = Output::Visibility;
            view.draw(world.camera, regular);
            auto const image = view.capture_linear(Output::Visibility);
            EXPECT_FLOAT_EQ(image.pixels.at(4U * (probe.request.y * width + probe.request.x)), probe.outside ? 1.F : 0.F);
        };

        // Keep the measured camera surface and any separate shadow origin
        // observable even when their visibility now agrees.
        auto const caster = sample->caster ? sample->caster->entity : 0U;
        std::cout << std::format("receiver {} z={:.7f} behind={:.7f} visibility={} caster={} projected={} compare={}/{} pages={}/{}\n",
                                 label, pos.z, behind, measured.visibility, caster, projected, measured.comparison.y, measured.comparison.z,
                                 page.resident, page.requested);
        if (technique != Technique::RayTraced) {
            EXPECT_EQ(lods.demand->shadows.quality, GeometryQuality::ExactSource);
            EXPECT_EQ(sample->source, ReceiverSource::Map);
            if (projected) {
                EXPECT_TRUE(includes(view.frame_plan().pass(Stage::Visibility).reads, FrameProduct::RayScene));
                auto const p = measured.origin_m;
                EXPECT_NEAR(p.z, source_panel_z(p.x, p.y), .00001);
            }
            if (technique == Technique::Hard) {
                EXPECT_EQ(measured.comparison.w, 1.F);
                EXPECT_EQ(measured.comparison.y < measured.comparison.z, probe.outside);
            }
            check_regular();
            continue;
        }
        EXPECT_EQ(sample->source, ReceiverSource::Ray);
        EXPECT_EQ(sample->ray_result, probe.outside ? ReceiverOcclusion::Clear : ReceiverOcclusion::Blocked);
        EXPECT_EQ(caster, probe.outside ? 0U : 7U);

        // The entire source panel is between z = +/-8 cm. Keep the sun
        // direction and measured bias fixed and change only the receiver.
        auto const source = view.project_source(sample->publication, world.sections.front().surface_key(), at_depth(-.1), at_depth(.1));
        ASSERT_EQ(source.status, ProjectionStatus::Unique);
        auto const anchor = source.position_m;
        EXPECT_NEAR(anchor.z, source_panel_z(anchor.x, anchor.y), .00001);
        auto const trace = [&](DirectX::XMFLOAT3 origin) {
            auto const d = measured.direction;
            return view.trace_shadow_segment(origin, {origin.x + 30.F * d.x, origin.y + 30.F * d.y, origin.z + 30.F * d.z},
                                             sample->publication);
        };
        auto const o = measured.origin_m;
        auto const actual = trace(o);
        EXPECT_EQ(actual.status, measured.visibility == 1.F ? ShadowSegmentStatus::Clear : ShadowSegmentStatus::Blocked);
        auto const bias = measured.bias_m;
        if (projected) {
            EXPECT_NEAR(o.x - bias.x, anchor.x, .00001);
            EXPECT_NEAR(o.y - bias.y, anchor.y, .00001);
            EXPECT_NEAR(o.z - bias.z, anchor.z, .00001);
        }
        auto const uncorrected = trace({pos.x + bias.x, pos.y + bias.y, pos.z + bias.z});
        auto const corrected = trace({anchor.x + bias.x, anchor.y + bias.y, anchor.z + bias.z});
        EXPECT_EQ(corrected.status, probe.outside ? ShadowSegmentStatus::Clear : ShadowSegmentStatus::Blocked);
        EXPECT_EQ(corrected.entity, probe.outside ? 0U : 7U);
        std::cout << std::format("source {} face={} z={:.7f} replay_caster={} source_caster={}\n", label, source.source_triangle, anchor.z,
                                 uncorrected.entity, corrected.entity);
        check_regular();
    }
    if (probe.pose == 0U && (pressure ? !gpu : cut.target != .5F))
        compare_local_receiver(view, world, frame, probe.outside ? 1U : 3U, at_depth);
}

TEST(RendererIndirectRouteGpu, CameraRecoveryPreservesShadowVisibility) {
    graphics::Device device(test::validation());
    // Both open-sky probes should see the sun. The indoor probe faces the
    // same light through wall 7, so dropping blockers cannot fix the test.
    constexpr ReceiverProbe probes[] = {{true, 0, {17, 42, 0}}, {true, 5, {16, 22, 0}}, {false, 0, {79, 23, 0}}};
    constexpr CameraCut     cuts[] = {{.002F, 24}, {.002F, 2048}, {.5F, 2048}, {1.F, 2048}, {2.F, 2048}, {4.F, 2048}};
    for (auto probe : probes) {
        for (bool gpu : {false, true}) {
            for (auto cut : cuts) {
                check_receiver(device, probe, gpu, cut);
            }
        }
    }
    // At this cut the open-sky receiver is buried by 8.7 mm. Both map
    // resolves must also find its source through the interleaved triangle SRV.
    SCOPED_TRACE("interleaved source triangles");
    check_receiver(device, probes[0], false, {2.F, 2048}, {.share_indexed_triangles = false});
}

void check_spot_lighting(Renderer& view, scene::RenderWorldSnapshot& world, FrameOptions frame, ShadowReceiverRequest request,
                         bool contact) {
    auto const technique = frame.technique;
    bool const traced = technique == Technique::RayTraced;
    auto const pixel = 4U * (request.y * width + request.x);
    // Match camera shading with an unshadowed light. The ordinary
    // compact and split passes must use the same local visibility.
    frame.output = Output::Lighting;
    frame.debug_light = 0;
    frame.ambient_occlusion = frame.environment_lighting = frame.surface_emission = false;
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;
    frame.specular_indirect = scene::SpecularIndirect::Off;
    auto const draw = [&] {
        view.draw(world.camera, frame);
        return view.capture_linear().pixels.at(pixel);
    };
    frame.technique = Technique::Off;
    float const clear = draw();
    ASSERT_GT(clear, .0001F);
    frame.technique = technique;
    for (bool split : {false, true}) {
        frame.split_material_resolve = split;
        auto const red = draw();
        EXPECT_TRUE(view.frame_plan().compact_material);
        EXPECT_EQ(view.frame_plan().effective.split_material_resolve, split);
        EXPECT_EQ(view.frame_plan().executes(Stage::LocalShadowMask), traced);
        EXPECT_NEAR(red, contact ? 0.F : clear, .00001F);
    }
    if (traced && !contact) {
        // The camera point is 19.997 degrees off axis. At the
        // source it is 20.046. Moving the connection outside a
        // spot's support must not expose the original receiver.
        auto& spot = world.lights[1].properties;
        spot.direction = {-.38506248F, -.11845876F, .91525647F};
        spot.inner_degrees = 20.F;
        spot.outer_degrees = 20.02F;
        static_cast<void>(test::publish(view, world, true));
        frame.split_material_resolve = false;
        frame.shadow_receiver = request;
        view.draw(world.camera, frame);
        auto const edge = view.shadow_receiver(request);
        ASSERT_TRUE(edge && edge->receiver);
        EXPECT_EQ(edge->source, ReceiverSource::Ray);
        EXPECT_EQ(edge->ray_result, ReceiverOcclusion::Blocked);
        EXPECT_TRUE(edge->sample.flags & ProjectionAttempted);
        EXPECT_FALSE(edge->sample.flags & ReceiverProjected);
        EXPECT_NEAR(edge->sample.origin_m.z - edge->sample.bias_m.z, edge->sample.position_m.z, .00001F);
    }
}

void check_deferred_point_face(Renderer& view, scene::RenderWorldSnapshot& world, FrameOptions frame, ShadowReceiverRequest request,
                               DirectX::XMFLOAT3 anchor) {
    // At the camera point |x| wins by 1.44 mm. At the source |y| wins
    // by 1 mm. Two face updates cover -X (1) but leave -Y (3) dirty.
    world.lights[1].position = {anchor.x + 1.25F, anchor.y + 1.251F, anchor.z - .75F};
    static_cast<void>(test::publish(view, world, true));
    frame.output = Output::Lighting;
    frame.debug_light = 0;
    frame.shadow_receiver = request;
    frame.shadow_update_budget = 2;
    for (bool ready : {false, true}) {
        view.draw(world.camera, frame);
        auto const result = view.shadow_receiver(request);
        ASSERT_TRUE(result && result->receiver);
        ASSERT_EQ(result->source, ReceiverSource::Map);
        auto const& sample = result->sample;
        EXPECT_TRUE(sample.flags & MapCovered);
        EXPECT_FALSE(sample.flags & DeferredMap);
        EXPECT_TRUE(sample.flags & ProjectionAttempted);
        EXPECT_EQ(bool(sample.flags & ReceiverProjected), ready);
        EXPECT_EQ(sample.region, ready ? 3U : 1U);
        EXPECT_NEAR(sample.origin_m.z, ready ? anchor.z : sample.position_m.z, .00001F);
        EXPECT_FLOAT_EQ(sample.visibility, ready ? 1.F : 0.F);
        auto const schedule = view.local_shadow_schedule();
        auto const face = std::ranges::find_if(schedule, [](auto const& update) { return update.slice == 3U; });
        ASSERT_NE(face, schedule.end());
        EXPECT_EQ(face->source, ready ? LocalShadowSource::Updated : LocalShadowSource::Missing);
    }
}

TEST(RendererIndirectRouteGpu, SourceProjectionDistinguishesContactAndAmbiguity) {
    graphics::Device device(test::validation());
    // At this pixel the sun drops .17 m per metre leftward, while the
    // exact grid drops at most .06. A source self-hit is impossible.
    constexpr DirectX::XMFLOAT3 sun{-1.F, 0.F, -.17F};
    auto const                  at_depth = [](double z) {
        double const pixel_m = (z + 4.5) * std::tan(24. * std::numbers::pi / 180.) / (height * .5);
        return DirectX::XMFLOAT3{float(-1.08 - 30.5 * pixel_m), float(-10.5 * pixel_m), float(z)};
    };
    double lo = -.08, hi = .08;
    for (unsigned i = 0; i < 32; ++i) {
        double const z = .5 * (lo + hi);
        auto const   point = at_depth(z);
        (z > source_panel_z(point.x, point.y) ? hi : lo) = z;
    }
    auto const expected = at_depth(.5 * (lo + hi));
    enum class Obstacle { Open, Solid, Masked, Layered, PastEmitter };
    enum class Connection { Sun, Spot, Point };
    using Layout = scene::RayTraversalMethod;
    auto const check = [&](float target, Obstacle kind, Layout layout, Connection light = Connection::Sun,
                           Technique technique = Technique::RayTraced) {
        bool const                  local = light != Connection::Sun;
        bool const                  traced = technique == Technique::RayTraced;
        ShadowReceiverRequest const request{17, 42, local ? 1U : 0U};
        bool const                  contact = kind == Obstacle::Solid;
        bool const                  masked = kind == Obstacle::Masked;
        bool const                  layered = kind == Obstacle::Layered;
        auto                        world = test::route::make_world(true);
        test::route::pose(world, true, 0);
        world.lights.front().properties.direction = sun;
        if (local) {
            // Keep the receiver's light independent of the primary direction
            // and of any visibility result computed for the sun.
            world.lights.resize(2);
            world.lights.front().properties.intensity = 0.F;
            world.lights.front().properties.shadows = false;
            if (light == Connection::Point) {
                // Raw receiver selects +Z, source selects -X.
                world.lights[1].kind = scene::LightKind::Point;
                world.lights[1].position = {expected.x + 2.002F, expected.y, expected.z - 2.F};
            }
        }
        auto const  emitter = world.lights[1].position;
        float const length = static_cast<float>(std::hypot(emitter.x - expected.x, emitter.y - expected.y, emitter.z - expected.z));
        DirectX::XMFLOAT3 const toward = local ? DirectX::XMFLOAT3{(emitter.x - expected.x) / length, (emitter.y - expected.y) / length,
                                                                   (emitter.z - expected.z) / length}
                                               : sun;
        if (contact || masked || kind == Obstacle::PastEmitter) {
            // The tiny contact is 12 mm from the source and misses the
            // camera. Use a larger obstacle for finite-resolution maps.
            auto& blocker = world.sections.emplace_back(test::section(1));
            blocker.primitive = 31;
            if (masked) {
                blocker.material.opacity = .25F;
                blocker.material.alpha_cutoff = .5F;
            }
            float const width_m = traced ? .0014F : .16F;
            float const distance = kind == Obstacle::PastEmitter ? length + .012F : traced ? .012F : .8F;
            test::set_scale(blocker, {width_m, width_m, width_m});
            test::set_translation(blocker,
                                  {expected.x + distance * toward.x, expected.y + distance * toward.y, expected.z + distance * toward.z});
        }
        if (layered) {
            auto&      panel = world.sections.front();
            auto       mesh = std::make_shared<assets::MeshAsset>(*panel.mesh);
            auto const offset = static_cast<unsigned>(mesh->vertices.size());
            for (auto vertex : panel.mesh->vertices) {
                vertex.position.z += .006F;
                mesh->vertices.push_back(vertex);
            }
            for (auto i : panel.mesh->indices)
                mesh->indices.push_back(i + offset);
            mesh->max.z += .006F;
            panel.mesh = std::move(mesh);
        }
        auto const label = std::format("px={} light={} technique={} obstacle={} layout={}", target, int(light), int(technique), int(kind),
                                       scene::ray_traversal_names.at(static_cast<unsigned>(layout)));
        SCOPED_TRACE(label);
        auto frame = options(Mode::RecoveredGeometry);
        frame.ray_build.traversal = layout;
        frame.ray_build.gpu_binary = layout == Layout::Compressed8;
        Renderer view(device, test::shader_assets(), {}, RendererLifetime::WaitForIdle, frame.ray_geometry_mode, frame.ray_build);
        view.resize(width, height);
        static_cast<void>(test::publish(view, world, true));
        frame.technique = technique;
        frame.static_mesh_lod_error_pixels = target;
        frame.mesh_page_budget_kib = 2048;
        frame.shadow_receiver = request;
        view.draw(world.camera, frame);
        auto const meshes = view.ray_mesh_layouts();
        auto const panel = std::ranges::find_if(meshes, [](auto const& mesh) { return mesh.entity == 1U && mesh.primitive == 0U; });
        ASSERT_NE(panel, meshes.end());
        EXPECT_EQ(panel->traversal, layout);
        EXPECT_EQ(panel->fallback, RayMeshFallback::None);
        EXPECT_EQ(panel->gpu_built, frame.ray_build.gpu_binary);
        auto const sample = view.shadow_receiver(request);
        ASSERT_TRUE(sample && sample->receiver);
        ASSERT_EQ(sample->source, traced ? ReceiverSource::Ray : ReceiverSource::Map);
        EXPECT_EQ(sample->light_entity, local ? 91U : 90U);
        ASSERT_EQ(sample->receiver->entity, 1U);
        ASSERT_EQ(sample->receiver->primitive, 0U);
        auto const& measured = sample->sample;
        auto const projection = view.project_source(sample->publication, world.sections.front().surface_key(), at_depth(-.1), at_depth(.1));
        std::cout << std::format("oblique {} z={} source_z={} visibility={} blocker_primitive={} flags={}\n", label, measured.position_m.z,
                                 projection.position_m.z, measured.visibility, sample->caster ? sample->caster->primitive : ~0U,
                                 measured.flags);
        if (layered) {
            EXPECT_EQ(projection.status, ProjectionStatus::Ambiguous);
            EXPECT_FALSE(measured.flags & ReceiverProjected);
            if (target == 2.F) {
                EXPECT_TRUE(measured.flags & ProjectionAttempted);
                EXPECT_TRUE(measured.flags & ProjectionAmbiguous);
            }
            return;
        }
        ASSERT_EQ(projection.status, ProjectionStatus::Unique);
        EXPECT_NEAR(projection.position_m.z, expected.z, .00001);
        if (target == 2.F) {
            EXPECT_GT(measured.position_m.z - expected.z, .001F);
            EXPECT_TRUE(measured.flags & ReceiverProjected);
            EXPECT_NEAR(measured.origin_m.z - (traced ? measured.bias_m.z : 0.F), expected.z, .00001);
            if (traced && local) {
                EXPECT_NEAR(measured.direction.x, toward.x, .00001);
                EXPECT_NEAR(measured.direction.y, toward.y, .00001);
                EXPECT_NEAR(measured.direction.z, toward.z, .00001);
                EXPECT_LT(measured.maximum_m, length);
                EXPECT_GT(measured.maximum_m, length - .001F);
            }
        } else {
            EXPECT_FALSE(measured.flags & ProjectionAttempted);
        }
        // Start 0.1 mm clear of the surface to exclude the endpoint.
        auto const end = local ? emitter : DirectX::XMFLOAT3{expected.x - 20.F, expected.y, expected.z - 3.4001F};
        auto const witness = view.trace_shadow_segment({expected.x, expected.y, expected.z - .0001F}, end, sample->publication);
        EXPECT_EQ(witness.status, contact ? ShadowSegmentStatus::Blocked : ShadowSegmentStatus::Clear);
        if (contact)
            EXPECT_EQ(witness.primitive, 31U);
        EXPECT_FLOAT_EQ(measured.visibility, contact ? 0.F : 1.F);
        if (traced)
            EXPECT_EQ(sample->caster ? sample->caster->primitive : ~0U, contact ? 31U : ~0U);
        if (!traced && light == Connection::Point)
            EXPECT_EQ(measured.region, 1U);
        auto const pixel = 4U * (request.y * width + request.x);
        if (local || layout != Layout::Compressed8) {
            frame.shadow_receiver.reset();
            frame.output = local ? Output::ShadowVisibility : Output::Visibility;
            frame.debug_light = request.light;
            view.draw(world.camera, frame);
            auto const image = view.capture_linear(frame.output);
            EXPECT_FLOAT_EQ(image.pixels.at(pixel), contact ? 0.F : 1.F);
        }
        if (light == Connection::Spot && target == 2.F && (kind == Obstacle::Open || contact))
            check_spot_lighting(view, world, frame, request, contact);
        if (light == Connection::Point && !traced && target == 2.F && kind == Obstacle::Open)
            check_deferred_point_face(view, world, frame, request, expected);
    };
    for (auto target : {.002F, 2.F}) {
        for (auto kind : {Obstacle::Open, Obstacle::Solid, Obstacle::Masked, Obstacle::Layered})
            check(target, kind, Layout::Compressed8);
    }
    for (auto layout : {Layout::Binary, Layout::Stackless, Layout::Wide4}) {
        check(2.F, Obstacle::Open, layout);
        check(2.F, Obstacle::Layered, layout);
    }
    for (auto target : {.002F, 2.F}) {
        for (auto kind : {Obstacle::Open, Obstacle::Solid, Obstacle::Masked, Obstacle::Layered, Obstacle::PastEmitter}) {
            check(target, kind, Layout::Compressed8, Connection::Spot);
            if (kind != Obstacle::PastEmitter)
                check(target, kind, Layout::Compressed8, Connection::Spot, Technique::Filtered);
        }
        for (auto kind : {Obstacle::Open, Obstacle::Solid}) {
            check(target, kind, Layout::Compressed8, Connection::Point);
            check(target, kind, Layout::Compressed8, Connection::Point, Technique::Hard);
        }
    }
}

// The same physical slot can hold a source, a camera page or a different
// section as demand changes. A stale link must never trigger a BLAS query.
TEST(RendererIndirectRouteGpu, SourceProjectionFollowsReaderAndSurfaceChanges) {
    graphics::Device device(test::validation());
    auto             world = test::route::make_world(true);
    test::route::pose(world, true, 0);
    Renderer view(device, test::shader_assets());
    view.resize(width, height);
    auto frame = options(Mode::Environment);
    frame.ambient_occlusion = false;
    frame.technique = Technique::Hard;
    frame.shadow_receiver = ShadowReceiverRequest{17, 42, 0};
    frame.static_mesh_lod_error_pixels = 2.F;
    auto const measure = [&](GeometryQuality rays, ReceiverSource expected, bool projected) {
        view.draw(world.camera, frame);
        auto const& lods = view.mesh_lods();
        ASSERT_TRUE(lods.demand);
        EXPECT_EQ(lods.demand->rays.quality, rays);
        if (rays == GeometryQuality::Inactive) {
            EXPECT_FALSE(includes(view.frame_plan().pass(Stage::Visibility).reads, FrameProduct::RayScene));
            EXPECT_FALSE(includes(view.frame_plan().pass(Stage::Lighting).reads, FrameProduct::RayScene));
        }
        auto const result = view.shadow_receiver(*frame.shadow_receiver);
        ASSERT_TRUE(result && result->receiver);
        ASSERT_EQ(result->receiver->entity, 1U);
        EXPECT_EQ(result->light_entity, 90U + frame.shadow_receiver->light);
        EXPECT_EQ(result->source, expected);
        auto const& sample = result->sample;
        EXPECT_EQ(bool(sample.flags & ProjectionAttempted), projected);
        EXPECT_EQ(bool(sample.flags & ReceiverProjected), projected);
        if (projected) {
            EXPECT_EQ(sample.visibility, 1.F);
            auto const pos = sample.position_m;
            EXPECT_GT(pos.z - source_panel_z(pos.x, pos.y), .001);
        }
    };
    static_cast<void>(test::publish(view, world, false));
    measure(GeometryQuality::Inactive, ReceiverSource::Map, false);
    static_cast<void>(test::publish(view, world, true));
    frame.technique = Technique::RayTraced;
    measure(GeometryQuality::ExactSource, ReceiverSource::Ray, true);
    frame.shadow_receiver->light = 1;
    measure(GeometryQuality::ExactSource, ReceiverSource::Ray, true);
    frame.shadow_receiver->light = 0;
    frame.match_camera_geometry = true;
    measure(GeometryQuality::MatchedCamera, ReceiverSource::Ray, false);
    frame.match_camera_geometry = false;
    std::rotate(world.sections.begin(), world.sections.begin() + 1, world.sections.end());
    static_cast<void>(test::publish(view, world, true));
    measure(GeometryQuality::ExactSource, ReceiverSource::Ray, true);
    world.sections.back().material.alpha_cutoff = .5F;
    static_cast<void>(test::publish(view, world, true));
    measure(GeometryQuality::ExactSource, ReceiverSource::Ray, false);
    world.sections.back().material.alpha_cutoff = 0.F;
    auto const original = world.sections.back().mesh;
    auto       animated = std::make_shared<assets::MeshAsset>(*original);
    animated->deformation_active = true;
    world.sections.back().mesh = animated;
    static_cast<void>(test::publish(view, world, true));
    measure(GeometryQuality::ExactSource, ReceiverSource::Ray, false);
    world.sections.back().mesh = original;
    static_cast<void>(test::publish(view, world, true));
    measure(GeometryQuality::ExactSource, ReceiverSource::Ray, true);
    static_cast<void>(test::publish(view, world, false));
    frame.technique = Technique::Hard;
    measure(GeometryQuality::Inactive, ReceiverSource::Map, false);
    frame.shadow_receiver->light = 1U;
    measure(GeometryQuality::Inactive, ReceiverSource::Map, false);
}

TEST(RendererIndirectRouteGpu, AuthoredSceneLightingBaseline) {
    graphics::Device device(test::validation());
    for (auto name : {"MaterialStudio.tscene", "Courtyard.tscene"}) {
        SCOPED_TRACE(name);
        auto const level = scene::open_scene(test::lab_level(name));
        auto const world = scene::extract_render_world(level.document, level.assets);
        ASSERT_GE(world.sections.size(), 10U);
        ASSERT_FALSE(world.lights.empty());
        Renderer view(device, test::shader_assets());
        view.resize(160, 90);
        static_cast<void>(test::publish(view, world, true));
        platform::LinearImage initial;
        for (auto mode : {"screen", "ray", "path", "return"}) {
            SCOPED_TRACE(mode);
            bool const   path = std::string_view(mode) == "path", ray = std::string_view(mode) == "ray";
            FrameOptions frame{.technique = Technique::RayTraced, .ambient_occlusion = false};
            frame.path_transport = path;
            frame.reference_samples = 1;
            frame.reference_bounces = 2;
            frame.specular_indirect = ray || path ? scene::SpecularIndirect::RayTraced : scene::SpecularIndirect::ScreenSpace;
            frame.diffuse_indirect = ray || path ? scene::DiffuseIndirect::Environment : scene::DiffuseIndirect::ScreenSpace;
            view.reset_surface_history();
            view.draw(world.camera, frame, FrameExecution::Wait);
            auto const completed = view.latest_completed_frame();
            ASSERT_TRUE(completed && completed->frame_id == view.last_recorded_frame_id());
            auto const& plan = completed->plan;
            ASSERT_TRUE(plan.available());
            ASSERT_EQ(plan.primary.effective, FrameProvider::HardwareRaster);
            ASSERT_EQ(plan.integrates_paths(), path);
            if (path) {
                EXPECT_EQ(completed->path_samples_generated, 1U);
            } else {
                EXPECT_EQ(plan.visibility.effective, FrameProvider::RayTracedShadows);
                EXPECT_EQ(plan.diffuse.effective, ray ? FrameProvider::EnvironmentDiffuse : FrameProvider::ScreenSpaceDiffuse);
                EXPECT_EQ(plan.specular.effective, ray ? FrameProvider::RayTracedReflections : FrameProvider::ScreenSpaceReflections);
            }
            auto const ids = view.capture_surface_ids();
            auto const absent =
                std::ranges::count_if(world.sections, [&](auto const& row) { return !std::ranges::contains(ids.pixels, row.id); });
            auto const covered = std::ranges::count_if(ids.pixels, [](auto id) { return id != 0; });
            EXPECT_GT(covered, 0);
            auto const            image = view.capture_linear();
            std::array<double, 3> sum{};
            float                 peak = 0;
            for (size_t i = 0; i < image.pixels.size(); ++i) {
                if (i % 4 == 3)
                    continue;
                float const value = image.pixels[i];
                ASSERT_TRUE(std::isfinite(value) && value >= 0);
                sum[i % 4] += value;
                peak = std::max(peak, value);
            }
            EXPECT_GT(peak, 0.F);
            auto const& mips = view.material_mips();
            std::cout << std::format(
                "{} {} {} sections={} lights={} absent={} covered={} textures={} streamed={} visibility={} slots={} samples={} sum={},{},{} peak={}\n",
                name, mode, completed->shader_variant(), world.sections.size(), world.lights.size(), absent, covered,
                view.footprints().textures.size(), mips.streamed, plan.executes(Stage::Visibility), plan.indirect.reflection_slots,
                completed->path_samples_generated, sum[0], sum[1], sum[2], peak);
            if (std::string_view(mode) == "screen")
                initial = image;
            else if (std::string_view(mode) == "return")
                test::require_close_images(
                    image, initial, 3, [](float, float expected) { return .002F * std::abs(expected) + 1e-6F; },
                    "Screen estimates after changing transport");
            if (std::string_view(mode) != "return")
                continue;
            // Keep the receiver IDs fixed. Measure camera direct light, then
            // remove a real source with the same camera contributions hidden.
            frame.direct_diffuse = frame.direct_specular = false;
            auto const delta = [&](platform::LinearImage const& before) {
                view.reset_surface_history();
                view.draw(world.camera, frame, FrameExecution::Wait);
                EXPECT_EQ(view.capture_surface_ids().pixels, ids.pixels);
                auto                  after = view.capture_linear();
                std::array<double, 3> change{};
                for (size_t i = 0; i < ids.pixels.size(); ++i)
                    if (ids.pixels[i])
                        for (unsigned c = 0; c < 3; ++c)
                            change[c] += std::abs(double(before.pixels[4 * i + c]) - after.pixels[4 * i + c]);
                std::cout << std::format("{} absolute receiver change {},{},{}\n", name, change[0], change[1], change[2]);
                EXPECT_GT(change[0] + change[1] + change[2], .01);
                return after;
            };
            auto       hidden = delta(image);
            auto       dark = world;
            bool const studio = std::string_view(name) == "MaterialStudio.tscene";
            auto const source = std::ranges::find(dark.lights, studio ? 7U : 57U, &scene::EvaluatedLight::entity);
            ASSERT_NE(source, dark.lights.end());
            if (studio) {
                using namespace DirectX;
                XMFLOAT3 local;
                XMStoreFloat3(&local, XMVector3TransformCoord(XMLoadFloat3(&source->position), world.camera.view()));
                double const ndc = local.x / (local.z * std::tan(world.camera.vertical_fov_degrees * std::numbers::pi / 360) * 160 / 90);
                ASSERT_GT(ndc, 1.);
                std::cout << "Cross light projected x=" << ndc << '\n';
            }
            source->properties.intensity = 0;
            static_cast<void>(test::publish(view, dark, true));
            static_cast<void>(delta(hidden));
        }
    }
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
                              {Mode::MixedGeometry, "low-mixed-geometry-no-recovery"},
                              {Mode::ExactIndexed, "low-exact-indexed"},
                              {Mode::RecoveredGeometry, "low-fixed-readers"},
                              {Mode::NoAo, "low-no-ao"},
                              {Mode::Deferred, "low-deferred-shadows"},
                              {Mode::Unavailable, "unavailable"},
                              {Mode::Specular, "specular-only"},
                              {Mode::Low, "low-matched", true},
                              {Mode::High, "high-matched", true}};
    for (bool outside : {false, true}) {
        auto const world = test::route::make_world(outside);
        auto const truth = reference(device, world, outside);
        Sequence   low, high, indexed;
        for (auto trial : cases) {
            ASSERT_NO_FATAL_FAILURE(replay(device, world, outside, trial, truth, low, high, indexed));
        }
    }
}
} // namespace
