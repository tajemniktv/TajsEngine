#include "material_trial_fixture.h"
#include "engine/graphics/diagnostics/options.h"
#include "tests/support/frame_measurement.h"
#include "tests/support/graphics.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <string_view>
#include <vector>

namespace {
using namespace tajs;
using namespace tajs::renderer;
using test::require;

constexpr unsigned width = 192, height = 128, cells = 512;

struct Result {
    SecondaryMeasurements events;
    SurfaceIdImage        ids;
    platform::LinearImage lighting, glossy, diffuse;
};

void check_work(Renderer const& viewer, FrameOptions const& frame) {
    auto const& plan = viewer.frame_plan();
    require(plan.available() && plan.effective.secondary == frame.secondary &&
                plan.effective.specular_indirect == scene::SpecularIndirect::RayTraced && plan.effective.uses_probes(),
            "Expected the requested diffuse and glossy material routes");
    require(plan.indirect.probe_updates == cells && plan.indirect.probe_queries == cells * probe_ray_count &&
                plan.indirect.reflection_slots == width * height && !viewer.probes_pending(),
            "Comparison requires one complete probe sweep and unrestricted reflections");
}

Result capture(Renderer& viewer, scene::Camera const& camera, FrameOptions frame, bool reduce) {
    frame.secondary = {.measure = true, .reduce_normals = reduce};
    viewer.draw(camera, frame, FrameExecution::Wait);
    check_work(viewer, frame);
    Result result{};
    result.events = viewer.capture_secondary();
    result.ids = viewer.capture_surface_ids();
    result.lighting = viewer.capture_linear();
    result.glossy = viewer.capture_linear(Output::Reflections);
    frame.output = Output::ProbeDiffuse;
    viewer.draw(camera, frame, FrameExecution::Wait);
    require(viewer.frame_plan().effective.secondary == frame.secondary && viewer.frame_plan().indirect.retained_cells == cells,
            "Probe preview must consume the measured atlas");
    result.diffuse = viewer.capture_linear(frame.output);
    return result;
}

void check_hits(SecondaryMeasurements const& full, SecondaryMeasurements const& reduced, bool emitting) {
    constexpr unsigned normal_omitted = 2, transmission = 4, coat = 8, emission = 16, masked = 32;
    ASSERT_EQ(full.hits.size(), cells * probe_ray_count);
    ASSERT_EQ(reduced.hits.size(), full.hits.size());
    unsigned hits = 0, omitted = 0, glass = 0, coated = 0, luminous = 0, cutouts = 0;
    for (std::size_t i = 0; i < full.hits.size(); ++i) {
        auto const& expected = full.hits[i];
        auto        actual = reduced.hits[i];
        bool const  skipped = (actual.flags & normal_omitted) != 0;
        actual.flags &= ~normal_omitted;
        ASSERT_EQ(actual, expected) << "probe ray " << i;
        // The fixture publishes one instance per section. The sixth is the
        // only plain dielectric with a normal map. Row zero denotes a miss.
        ASSERT_EQ(skipped, actual.row == 6U) << "probe ray " << i;
        if (!actual.row) {
            ASSERT_EQ(actual, SecondaryProbeHit{});
            continue;
        }
        ASSERT_TRUE(std::isfinite(actual.distance) && actual.distance > 0);
        ASSERT_FALSE(skipped && (actual.flags & (transmission | coat | emission | masked)));
        ++hits;
        omitted += skipped;
        glass += (actual.flags & transmission) != 0;
        coated += (actual.flags & coat) != 0;
        luminous += (actual.flags & (emission | masked)) == (emission | masked);
        cutouts += (actual.flags & (emission | masked)) == masked;
    }
    EXPECT_GT(omitted, 0U);
    EXPECT_GT(glass, 0U);
    EXPECT_GT(coated, 0U);
    EXPECT_GT(cutouts, 0U);
    EXPECT_EQ(luminous > 0U, emitting);
    EXPECT_GT(full.glossy.acquired, 0U);
    EXPECT_EQ(full.glossy.acquired, reduced.glossy.acquired);
    EXPECT_EQ(full.glossy.misses, reduced.glossy.misses);
    for (auto const* events : {&full, &reduced}) {
        EXPECT_EQ(events->diffuse.acquired, hits);
        EXPECT_EQ(events->diffuse.misses, full.hits.size() - hits);
        EXPECT_EQ(events->diffuse.lookups + events->glossy.lookups, 0U);
    }
    std::cout << "probe_hits=" << hits << " omitted_detail_normals=" << omitted << " transmission=" << glass << " coat=" << coated
              << " masked_nonemissive=" << cutouts << " masked_emissive=" << luminous << " glossy_hits=" << full.glossy.acquired << '\n';
}

// Scene-linear RGB. A signed mean per channel exposes color bleeding that
// cancels in an aggregate luminance score.
double report(std::string_view label, platform::LinearImage const& baseline, platform::LinearImage const& candidate,
              SurfaceIdImage const& ids, scene::EntityId region = 0) {
    require(ids.pixels.size() == width * height && baseline.pixels.size() == width * height * 4U &&
                candidate.pixels.size() == baseline.pixels.size(),
            "Unexpected material comparison extent");
    double                count = 0, sum = 0, peak = 0;
    std::array<double, 3> bias{};
    for (std::size_t pixel = 0; pixel < ids.pixels.size(); ++pixel) {
        if (region && ids.pixels[pixel] != region) {
            continue;
        }
        ++count;
        for (unsigned c = 0; c < 3; ++c) {
            auto const   i = pixel * 4 + c;
            double const delta = static_cast<double>(candidate.pixels[i]) - baseline.pixels[i];
            require(std::isfinite(delta), "Nonfinite material comparison");
            bias[c] += delta;
            sum += std::abs(delta);
            peak = std::max(peak, std::abs(delta));
        }
    }
    require(count > 0, "Empty comparison region");
    std::cout << label << " pixels=" << count << " MAE=" << sum / (3 * count) << " max=" << peak << " mean_delta_rgb=" << bias[0] / count
              << ',' << bias[1] / count << ',' << bias[2] / count << '\n';
    return bias[1];
}

void time_sweeps(Renderer& viewer, scene::Camera const& camera, FrameOptions frame, Result const& full, Result const& reduced) {
    std::array<std::vector<double>, 2> total, probes;
    // Alternating policies invalidates the probe atlas without changing the
    // camera, the scene or the ray seeds. Discard both PSO warmups.
    constexpr unsigned warmup = 4, samples = 24;
    for (unsigned pair = 0; pair < warmup + samples; ++pair) {
        for (unsigned mode : {0U, 1U}) {
            frame.secondary = {.reduce_normals = mode != 0};
            viewer.draw(camera, frame, FrameExecution::Wait);
            check_work(viewer, frame);
            auto const completed = viewer.latest_completed_frame();
            require(completed && completed->frame_id == viewer.last_recorded_frame_id() && !completed->plan.effective.secondary.measure,
                    "Expected the current uninstrumented material comparison frame");
            if (pair >= warmup) {
                auto const cost = test::frame_cost(*completed);
                total[mode].push_back(cost.total_ms);
                probes[mode].push_back(cost.pass_ms[static_cast<unsigned>(Stage::Probes)]);
            }
            if (pair == warmup - 1) {
                auto const& expected = mode ? reduced : full;
                EXPECT_TRUE(viewer.capture_linear().pixels == expected.lighting.pixels);
                EXPECT_TRUE(viewer.capture_linear(Output::Reflections).pixels == expected.glossy.pixels);
            }
        }
    }
    for (unsigned mode : {0U, 1U}) {
        std::cout << (mode ? "reduced" : "full") << " samples=" << samples << " gpu_ms_p50=" << test::percentile(total[mode], .5)
                  << " gpu_ms_p95=" << test::percentile(total[mode], .95) << " probes_ms_p50=" << test::percentile(probes[mode], .5)
                  << " probes_ms_p95=" << test::percentile(probes[mode], .95) << '\n';
    }
}

TEST(RendererMaterialTrialHardware, DiffuseDetailNormals) {
    graphics::Device device(test::validation());
    auto const       diagnostics_options = graphics::graphics_diagnostics_options();
    if (device.capabilities().resource_binding < D3D12_RESOURCE_BINDING_TIER_2 || !device.timestamp_frequency() ||
        !diagnostics_options.gpu_timestamps || diagnostics_options.ray_counters || device.diagnostics_status().gpu_validation) {
        GTEST_SKIP() << "Material comparison needs binding tier 2 and timestamps without GPU validation or ray counters";
    }
    Renderer viewer(device, test::shader_assets());
    viewer.resize(width, height);
    auto world = test::material_trial::world();
    test::publish(viewer, world, true);
    FrameOptions frame;
    frame.technique = Technique::RayTraced;
    frame.ambient_occlusion = false;
    frame.diffuse_indirect = scene::DiffuseIndirect::Probes;
    frame.probe_spacing = 1.F;
    frame.probe_radius = 12.F;
    frame.probe_updates_per_frame = cells;
    frame.specular_indirect = scene::SpecularIndirect::RayTraced;

    auto const full = capture(viewer, world.camera, frame, false);
    auto const reduced = capture(viewer, world.camera, frame, true);
    check_hits(full.events, reduced.events, true);
    ASSERT_TRUE(full.ids.pixels == reduced.ids.pixels);
    EXPECT_TRUE(full.glossy.pixels == reduced.glossy.pixels);
    report("glossy", full.glossy, reduced.glossy, full.ids);
    report("probe_diffuse", full.diffuse, reduced.diffuse, full.ids);
    report("floor_bleed", full.diffuse, reduced.diffuse, full.ids, 1);
    report("lighting", full.lighting, reduced.lighting, full.ids);
    report("mirror", full.lighting, reduced.lighting, full.ids, 5);
    report("transmission", full.lighting, reduced.lighting, full.ids, 7);
    report("coat", full.lighting, reduced.lighting, full.ids, 8);
    time_sweeps(viewer, world.camera, frame, full, reduced);

    world.sections.at(9).material.emission = {};
    test::publish(viewer, world, true);
    auto const dark_full = capture(viewer, world.camera, frame, false);
    auto const dark_reduced = capture(viewer, world.camera, frame, true);
    check_hits(dark_full.events, dark_reduced.events, false);
    EXPECT_TRUE(dark_full.glossy.pixels == dark_reduced.glossy.pixels);
    // The floor cannot see primary emission in the isolated probe output.
    // The green leaf's contribution must reach it in both modes.
    EXPECT_GT(report("full_emission", dark_full.diffuse, full.diffuse, full.ids, 1), 0.);
    EXPECT_GT(report("reduced_emission", dark_reduced.diffuse, reduced.diffuse, full.ids, 1), 0.);
}
} // namespace
