#include "tests/native/renderer/direct_light_fixture.h"
#include "tests/support/frame_measurement.h"
#include "tests/support/graphics.h"

#include "engine/graphics/diagnostics/options.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <memory>
#include <vector>

namespace {
using namespace tajs;
using namespace renderer;
using test::require;
using Trial = AnalyticLightTrial;

constexpr unsigned width = 64, height = 40, batch = 8, frames = 16;
static_assert(width * height * batch * 3U < PathSchedule::bounce_slots);

scene::RenderWorldSnapshot two_rooms() {
    using namespace DirectX;
    scene::RenderWorldSnapshot world;
    world.environment.strength = 0;
    world.camera.position = {0, 0, -6};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 6.F;
    world.camera.orthographic_height_m = 3.75F;

    auto plane = [&](scene::EntityId id, XMFLOAT3 center, float w, float h, float angle) -> auto& {
        auto& surface = world.sections.emplace_back(test::direct_light::square(id, false));
        XMStoreFloat4x4(&surface.transform,
                        XMMatrixScaling(w, h, 1.F) * XMMatrixRotationY(angle) * XMMatrixTranslationFromVector(XMLoadFloat3(&center)));
        surface.material.base_color = {.8F, .8F, .8F};
        return surface;
    };
    // Two disjoint regions. A front-facing receiver on the left and a
    // 45-degree mirror on the right, looking through a doorway along +X.
    plane(1, {-1.5F, 0, 0}, 3.F, 3.8F, 0);
    auto& mirror = plane(2, {1.5F, 0, 0}, 4.24F, 3.8F, -XM_PIDIV4);
    mirror.material.specular_factor = 1.F;
    mirror.material.metallic = 1.F;
    mirror.material.roughness = .015F;
    plane(3, {6, 0, 0}, 4.4F, 4.2F, XM_PIDIV2);
    auto& lamp = plane(4, {5, .95F, -.85F}, .28F, .28F, -XM_PIDIV2);
    lamp.material.emission = {80.F, 16.F, 4.F};
    for (float side : {-1.F, 1.F}) {
        auto& jamb = plane(side < 0 ? 5 : 6, {3.8F, 0, side * 1.65F}, 1.F, 4.2F, XM_PIDIV2);
        jamb.material.double_sided = true;
    }
    auto& screen = plane(7, {5.5F, .48F, -.48F}, 1.2F, 1.3F, XM_PIDIV2);
    screen.material.double_sided = true;
    auto mesh = std::make_shared<assets::MeshAsset>(*screen.mesh);
    for (auto& v : mesh->vertices) {
        v.uv = {v.position.x + .5F, v.position.y + .5F};
    }
    screen.mesh = std::move(mesh);
    auto image = std::make_shared<assets::ImageAsset>();
    image->encoded.resize(18U + 4U * 4U * 4U);
    image->encoded[2] = 2;
    image->encoded[12] = image->encoded[14] = 4;
    image->encoded[16] = 32;
    image->encoded[17] = 0x28;
    for (unsigned i = 0; i < 16; ++i) {
        auto* pixel = image->encoded.data() + 18U + 4U * i;
        pixel[0] = pixel[1] = pixel[2] = 180;
        pixel[3] = ((i / 4U + i) % 2U) == 0 ? 255 : 0;
    }
    screen.material.base_color_texture.image = std::move(image);
    screen.material.alpha_cutoff = .5F;

    // Mix a dense overlap, a sparse receiver, a second bank outside the
    // primary view and disjoint ranges. All can be selected by the global arm.
    auto light = [&](XMFLOAT3 position, float range, float intensity) {
        scene::EvaluatedLight row;
        row.entity = world.lights.size() + 10U;
        row.kind = scene::LightKind::Point;
        row.position = position;
        row.properties.intensity = intensity;
        row.properties.range = range;
        row.properties.shadows = true;
        row.properties.color = {1.F, .82F, .65F};
        world.lights.push_back(row);
    };
    for (unsigned i = 0; i < 20; ++i) {
        light({-1.6F + .065F * float(i % 5U), .9F + .06F * float(i / 5U), -.62F}, 1.12F, .15F);
    }
    for (unsigned i = 0; i < 8; ++i) {
        light({-2.7F + .8F * float(i % 4U), -1.4F + 1.1F * float(i / 4U), -.85F}, 1.8F, .6F);
        light({5.2F, -1.F + 2.F * float(i / 4U), -1.5F + float(i % 4U)}, 1.95F, .6F);
    }
    for (unsigned i = 0; i < 60; ++i) {
        light({12.F + float(i % 10U), float(i / 10U), -2.F}, 1.5F, 1.F);
    }
    return world;
}

struct Settings {
    graphics::GraphicsDiagnosticsOptions prior = graphics::graphics_diagnostics_options();
    void counters(bool enabled) const {
        auto next = prior;
        next.gpu_timestamps = true;
        next.ray_counters = enabled;
        graphics::configure_graphics_diagnostics(next);
    }
    ~Settings() { graphics::configure_graphics_diagnostics(prior); }
};

TEST(RendererDirectLightHardware, ReceiverClustersKeepAllOverlappingLights) {
    Settings settings;
    settings.counters(false);
    graphics::Device device(test::validation());
    if (!device.timestamp_frequency()) {
        GTEST_SKIP() << "Direct queue GPU timestamps unavailable.";
    }
    Renderer view(device, test::shader_assets());
    view.resize(width, height);
    auto world = two_rooms();
    test::publish(view, world, true);
    FrameOptions frame{.technique = Technique::RayTraced, .ambient_occlusion = false};
    frame.visibility_buffer = true;
    auto const draw = [&](Trial trial) {
        frame.light_trial = trial;
        view.draw(world.camera, frame);
        auto const completed = view.latest_completed_frame();
        require(completed && completed->frame_id == view.last_recorded_frame_id() && completed->plan.available() &&
                    completed->plan.effective.visibility_buffer && completed->plan.effective.technique == Technique::RayTraced,
                "Receiver comparison needs visibility shading and shadow rays");
        return completed;
    };
    auto const initial = draw(Trial::None);
    EXPECT_FALSE(initial->plan.executes(Stage::ReceiverLights));
    auto const control = view.capture_linear();
    auto const ids = view.capture_surface_ids();
    EXPECT_GT(std::ranges::count(ids.pixels, 1U), 0);
    EXPECT_GT(std::ranges::count(ids.pixels, 2U), 0);
    EXPECT_EQ(std::ranges::count(ids.pixels, 3U), 0);
    EXPECT_EQ(std::ranges::count(ids.pixels, 4U), 0);
    auto const populated = draw(Trial::ReceiverClusters);
    if (!populated->plan.availability.receiver_lists_supported) {
        EXPECT_EQ(populated->plan.effective.light_trial, Trial::None);
        EXPECT_FALSE(populated->plan.executes(Stage::ReceiverLights));
        EXPECT_EQ(control.pixels, view.capture_linear().pixels);
        GTEST_SKIP() << "Receiver lists require the extended scene descriptor table and admitted storage.";
    }
    ASSERT_TRUE(populated->plan.executes(Stage::ReceiverLights));
    auto const lists = view.capture_receiver_lights();
    ASSERT_EQ(lists.size(), (width / 8U) * (height / 8U) * 16U);
    unsigned overflow = 0, sparse = 0, candidates = 0;
    for (std::size_t offset = 0; offset < lists.size(); offset += 16U) {
        auto const count = lists[offset];
        if (count == 255U) {
            ++overflow;
            continue;
        }
        ASSERT_LE(count, 15U);
        sparse += count > 0;
        candidates += count;
        for (unsigned i = 1; i <= count; ++i) {
            ASSERT_GT(lists[offset + i], 0U);
            ASSERT_LE(lists[offset + i], world.lights.size());
            if (i > 1U) {
                EXPECT_GT(lists[offset + i], lists[offset + i - 1]);
            }
        }
    }
    EXPECT_GT(overflow, 0U);
    EXPECT_GT(sparse, 0U);
    auto const match = [&] {
        auto const truth = view.capture_linear();
        draw(Trial::ReceiverClusters);
        test::require_close_images(
            view.capture_linear(), truth, 3, [](float a, float b) { return .001F * std::max({1.F, std::abs(a), std::abs(b)}); },
            "Clustered receiver versus complete spatial lighting");
    };
    draw(Trial::None);
    match();

    std::array<double, 21> tree{}, clustered{}, build{};
    for (unsigned i = 0; i < tree.size(); ++i) {
        for (unsigned arm = 0; arm < 2; ++arm) {
            bool const use_clusters = (arm + i) % 2U == 0;
            auto const result = draw(use_clusters ? Trial::ReceiverClusters : Trial::None);
            auto const cost = test::frame_cost(*result);
            if (use_clusters) {
                ASSERT_TRUE(result->plan.executes(Stage::ReceiverLights));
                clustered[i] = cost.total_ms;
                build[i] = cost.pass_ms[static_cast<unsigned>(Stage::ReceiverLights)];
            } else {
                tree[i] = cost.total_ms;
            }
        }
    }
    // A very bright *late* light overlaps the same dense receiver. This
    // distinguishes exact overflow handling from keeping the first 15 rows.
    auto late = world.lights.front();
    late.entity = 300;
    late.properties.intensity *= 200.F;
    world.lights.push_back(late);
    test::publish(view, world, true);
    draw(Trial::None);
    auto const bright = view.capture_linear();
    double     gain = 0;
    for (std::size_t i = 0; i < bright.pixels.size(); i += 4) {
        gain += bright.pixels[i] - control.pixels[i];
    }
    EXPECT_GT(gain, 10.);
    match();
    // A partial edge tile must visit every in-bounds receiver exactly once.
    view.resize(width + 3U, height - 1U);
    world.camera.position.x = .4F;
    draw(Trial::None);
    match();
    EXPECT_EQ(view.capture_receiver_lights().size(), 9U * 5U * 16U);
    std::cout << "Receiver lists 64x40 tiles=" << lists.size() / 16 << " logical_bytes=" << lists.size() << " sparse=" << sparse
              << " overflow=" << overflow << " listed=" << candidates << " tree_ms=" << test::percentile(tree, .5)
              << " tiled_ms=" << test::percentile(clustered, .5) << " list_ms=" << test::percentile(build, .5)
              << " tree_p95=" << test::percentile(tree, .95) << " tiled_p95=" << test::percentile(clustered, .95) << '\n';
}

struct Region {
    double   sum = 0, variance = 0;
    unsigned count = 0;
    double mean() const { return sum / count; }
};

struct TrialRun {
    Region             direct, reflected;
    double             total_ms = 0, p95 = 0;
    std::uint64_t      candidates = 0, shadows = 0, paths = 0;
    std::vector<float> raw;
};

// Each image is a cumulative mean. Recover the contribution of the fresh
// batch before computing per-pixel variance, then average across the ROI.
TrialRun sample_lights(Renderer& view, scene::Camera const& camera, Settings const& settings, Trial trial, unsigned bounces,
                       bool instrument = false, unsigned batches = frames) {
    settings.counters(instrument);
    view.reset_surface_history();
    FrameOptions frame;
    frame.output = trial == Trial::None ? Output::PathReference : Output::Lighting;
    frame.path_transport = frame.software_primary = true;
    if (trial == Trial::WorldAllHits) {
        frame.direct_light_sampling = scene::DirectLightSampling::SpatialReservoir;
    } else {
        frame.light_trial = trial;
    }
    frame.reference_bounces = bounces;
    frame.mesh_light_sampling = true;
    frame.reference_samples = batch * batches;
    frame.reference_samples_per_frame = float(batch);
    TrialRun            result;
    std::vector<double> squared(width * height), cost;
    result.raw.resize(width * height * 4U);
    for (unsigned i = 0; i < batches; ++i) {
        view.draw(camera, frame);
        auto const completed = view.latest_completed_frame();
        require(completed && completed->frame_id == view.last_recorded_frame_id() && completed->plan.available() &&
                    !completed->plan.raster_path_primary && completed->plan.effective.light_trial == trial &&
                    completed->plan.effective.direct_light_sampling == frame.direct_light_sampling &&
                    completed->plan.executes(Stage::Reference) && completed->path_phase_count == 1U &&
                    completed->path_sample_begin == i * batch && completed->path_samples_generated == batch &&
                    completed->plan.effective.reference_bounces == bounces &&
                    completed->plan.effective.mesh_light_sampling == (bounces >= 2U) && completed->ray_counters.instrumented == instrument,
                "All-hit light trial requires equal fresh sample batches");
        if (instrument) {
            auto const& counters = completed->ray_counters;
            require(counters.status == diagnostics::Status::Valid, "A complete counter replay is required");
            result.candidates += counters.values[15];
            result.shadows += counters.values[17];
            result.paths += counters.values[8];
        } else {
            cost.push_back(test::frame_cost(*completed).total_ms);
        }
        auto image = view.capture_linear(frame.output);
        require(image.pixels.size() == result.raw.size(), "Missing light comparison pixels");
        for (std::size_t p = 0; p < squared.size(); ++p) {
            double const fresh = double(i + 1U) * image.pixels[4 * p] - double(i) * result.raw[4 * p];
            require(std::isfinite(fresh), "Nonfinite scene-linear sample");
            squared[p] += fresh * fresh;
        }
        result.raw = std::move(image.pixels);
    }
    if (!instrument) {
        result.total_ms = test::percentile(cost, .5);
        result.p95 = test::percentile(cost, .95);
    }
    auto const observe = [&](Region& region, unsigned x, unsigned y) {
        auto const   p = y * width + x;
        double const value = result.raw[4U * p];
        region.sum += value;
        region.variance += std::max(0., squared[p] / batches - value * value);
        ++region.count;
    };
    for (unsigned y = 11; y < 29; ++y) {
        for (unsigned x = 5; x < 27; ++x) {
            observe(result.direct, x, y);
        }
        for (unsigned x = 45; x < 57; ++x) {
            observe(result.reflected, x, y);
        }
    }
    return result;
}

TEST(RendererDirectLightHardware, AllHitProposalsUseReceiverSpaceAndFreshVisibility) {
    Settings settings;
    settings.counters(false);
    graphics::Device device(test::validation());
    if (!device.timestamp_frequency()) {
        GTEST_SKIP() << "Direct queue GPU timestamps unavailable.";
    }
    Renderer view(device, test::shader_assets());
    view.resize(width, height);
    auto world = two_rooms();
    test::publish(view, world, true);
    constexpr std::array    arms{Trial::None, Trial::UniformAllHits, Trial::WorldAllHits};
    std::array<TrialRun, 3> primary, complete;
    for (unsigned bounces : {1U, 3U}) {
        auto& runs = bounces == 1 ? primary : complete;
        for (unsigned i = 0; i < arms.size(); ++i) {
            SCOPED_TRACE(i);
            SCOPED_TRACE(bounces);
            auto const mode = arms[i];
            auto&      run = runs[i];
            run = sample_lights(view, world.camera, settings, mode, bounces);
            auto const counts = sample_lights(view, world.camera, settings, mode, bounces, true, 2);
            EXPECT_EQ(counts.paths, 2U * batch * width * height);
            EXPECT_GT(counts.candidates, 0U);
            EXPECT_GT(counts.shadows, 0U);
            run.candidates = counts.candidates;
            run.shadows = counts.shadows;
            std::cout << "Analytic trial arm=" << i << " bounces=" << bounces << " direct_red=" << run.direct.mean()
                      << " reflected_red=" << run.reflected.mean() << " direct_var=" << run.direct.variance / run.direct.count
                      << " reflected_var=" << run.reflected.variance / run.reflected.count << " median_ms=" << run.total_ms
                      << " p95_ms=" << run.p95 << " replay_paths=" << counts.paths << " candidates=" << counts.candidates
                      << " shadow_queries=" << counts.shadows << '\n';
        }
        EXPECT_EQ(runs[1].candidates, runs[2].candidates);
        EXPECT_LE(runs[1].shadows * 8U, runs[1].candidates);
        EXPECT_LE(runs[2].shadows * 8U, runs[2].candidates);
    }
    auto const indirect = [&](unsigned i) { return complete[i].reflected.mean() - primary[i].reflected.mean(); };
    EXPECT_GT(complete[1].candidates, primary[1].candidates);
    ASSERT_GT(primary[0].direct.mean(), .01);
    ASSERT_GT(indirect(0), .01);
    for (unsigned i = 1; i < arms.size(); ++i) {
        EXPECT_NEAR(primary[i].direct.mean(), primary[0].direct.mean(), .05 * primary[0].direct.mean());
        EXPECT_NEAR(indirect(i), indirect(0), .07 * indirect(0));
    }
    // The editor defaults to raster first hits. Switching that view to raw
    // reference must discard the trial history and restore the exact prefix.
    settings.counters(false);
    FrameOptions interactive;
    interactive.path_transport = true;
    interactive.direct_light_sampling = scene::DirectLightSampling::SpatialReservoir;
    interactive.reference_bounces = 3;
    interactive.reference_samples = batch * 2U;
    interactive.reference_samples_per_frame = float(batch);
    interactive.mesh_light_sampling = true;
    view.draw(world.camera, interactive);
    auto displayed = view.latest_completed_frame();
    ASSERT_TRUE(displayed && displayed->plan.raster_path_primary);
    EXPECT_EQ(displayed->plan.effective.light_trial, Trial::WorldAllHits);
    EXPECT_EQ(displayed->path_sample_begin, 0U);
    interactive.output = Output::PathReference;
    view.draw(world.camera, interactive);
    displayed = view.latest_completed_frame();
    ASSERT_TRUE(displayed && !displayed->plan.raster_path_primary);
    EXPECT_EQ(displayed->plan.direct_sampling_fallback, FrameFallback::SpatialLightsUnsupported);
    EXPECT_EQ(displayed->path_sample_begin, 0U);
    EXPECT_EQ(displayed->path_samples_generated, batch);
    auto const prefix = view.capture_linear(Output::PathReference);
    EXPECT_EQ(sample_lights(view, world.camera, settings, Trial::None, 3, false, 1).raw, prefix.pixels);

    // Keep forward mesh sampling and reciprocal continuation MIS active in
    // both arms. Confirm the off-camera source and its cutout have leverage.
    world.sections.pop_back();
    test::publish(view, world, true);
    auto const open = sample_lights(view, world.camera, settings, Trial::None, 3);
    world.sections[3].material.emission_strength = 0;
    test::publish(view, world, true);
    auto const dark = sample_lights(view, world.camera, settings, Trial::None, 3);
    std::cout << "Reflected red without cutout=" << open.reflected.mean() << " with lamp disabled=" << dark.reflected.mean() << '\n';
    EXPECT_GT(open.reflected.mean(), dark.reflected.mean() + .01);
    EXPECT_GT(std::abs(open.reflected.mean() - complete[0].reflected.mean()), .005);
}
} // namespace
