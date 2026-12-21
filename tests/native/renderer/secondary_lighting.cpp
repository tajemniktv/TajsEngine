#include "tests/native/renderer/mixed_lights_fixture.h"
#include "tests/support/frame_measurement.h"
#include "tests/support/graphics.h"

#include "engine/assets/procedural_sky.h"
#include "engine/graphics/diagnostics/options.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <memory>
#include <numeric>
#include <vector>

namespace {
using namespace tajs;
using namespace renderer;
using test::require;
using Image = platform::LinearImage;
constexpr unsigned width = 64, height = 40, capacity = 8192, refresh = 32;
constexpr unsigned budget = width * height + refresh * probe_ray_count;

FrameOptions lighting(bool diffuse = true, bool glossy = true) {
    FrameOptions frame{.technique = Technique::RayTraced, .ambient_occlusion = false};
    frame.specular_indirect = glossy ? scene::SpecularIndirect::RayTraced : scene::SpecularIndirect::Environment;
    frame.diffuse_indirect = diffuse ? scene::DiffuseIndirect::Probes : scene::DiffuseIndirect::Environment;
    frame.probe_spacing = 2.F;
    frame.probe_radius = 12.F;
    frame.probe_updates_per_frame = refresh;
    frame.indirect_ray_budget = budget;
    return frame;
}

struct Diagnostics {
    graphics::GraphicsDiagnosticsOptions prior = graphics::graphics_diagnostics_options();
    Diagnostics() {
        auto next = prior;
        next.gpu_timestamps = true;
        next.ray_counters = false;
        graphics::configure_graphics_diagnostics(next);
    }
    ~Diagnostics() { graphics::configure_graphics_diagnostics(prior); }
};

struct Pair {
    std::shared_ptr<RenderResources> resources;
    Renderer                         full, table;
    explicit Pair(graphics::Device& device)
        : resources(std::make_shared<RenderResources>(device)), full(device, test::shader_assets(), resources),
          table(device, test::shader_assets(), resources) {
        full.resize(width, height);
        table.resize(width, height);
    }
    void publish(scene::RenderWorldSnapshot const& world) {
        test::publish(full, world, true);
        test::publish(table, world, true);
    }
};

struct Snapshot {
    SecondaryMeasurements events;
    Image                 lighting, reflections;
};

double mae(Image const& a, Image const& b) {
    require(!a.pixels.empty() && a.pixels.size() == b.pixels.size(), "Missing comparison image");
    double error = 0;
    for (std::size_t i = 0; i < a.pixels.size(); ++i) {
        require(std::isfinite(a.pixels[i]) && std::isfinite(b.pixels[i]), "Nonfinite indirect lighting");
        if (i % 4U != 3U) {
            error += std::abs(double(a.pixels[i]) - b.pixels[i]);
        }
    }
    return error / double(a.pixels.size() / 4U * 3U);
}

Snapshot compare(Pair& views, scene::Camera const& camera, FrameOptions frame, unsigned entries = capacity) {
    auto draw = [&](Renderer& view, unsigned slots) {
        frame.secondary = {.entries = slots, .measure = true};
        view.draw(camera, frame);
        auto const& plan = view.frame_plan();
        require(plan.available() && plan.effective.secondary == frame.secondary && plan.uses_probes == frame.uses_probes() &&
                    plan.effective.specular_indirect == frame.specular_indirect,
                "Secondary comparison requires the selected providers");
        Snapshot result{view.capture_secondary(), view.capture_linear(), {}};
        if (frame.has_reflections()) {
            result.reflections = view.capture_linear(Output::Reflections);
        }
        auto const& counts = result.events;
        require(counts.diffuse.queries == plan.indirect.probe_queries && counts.hits.size() == counts.diffuse.queries &&
                    counts.glossy.queries <= plan.indirect.reflection_slots && counts.glossy.queries + counts.diffuse.queries <= budget,
                "Reported secondary work disagrees with acquired rays");
        for (auto const& events : {counts.diffuse, counts.glossy}) {
            require(events.acquired + events.misses <= events.queries && events.lookups == (slots ? events.acquired : 0U) &&
                        events.lookups == events.stored + events.reused + events.collisions &&
                        events.mismatches <= events.lookups - events.reused,
                    "Unaccounted lookup or lost fresh fallback");
        }
        return result;
    };
    auto const fresh = draw(views.full, 0U);
    auto       cached = draw(views.table, entries);
    EXPECT_EQ(fresh.events.glossy.queries, cached.events.glossy.queries);
    EXPECT_EQ(fresh.events.glossy.acquired, cached.events.glossy.acquired);
    EXPECT_EQ(fresh.events.glossy.misses, cached.events.glossy.misses);
    EXPECT_TRUE(fresh.events.hits == cached.events.hits);
    EXPECT_TRUE(views.full.capture_surface_ids().pixels == views.table.capture_surface_ids().pixels);
    EXPECT_EQ(mae(fresh.lighting, cached.lighting), 0.);
    EXPECT_TRUE(fresh.reflections.pixels == cached.reflections.pixels);
    if (!cached.events.previous_valid) {
        EXPECT_EQ(cached.events.diffuse.reused + cached.events.glossy.reused, 0U);
    }
    return cached;
}

void sky(scene::RenderWorldSnapshot& world, float coverage) {
    world.environment.sky = assets::ProceduralSkyParameters{.width = 32U, .height = 16U, .cloud_coverage = coverage};
    world.environment.celestial = scene::evaluate_sky_clock({});
    world.environment.strength = .15F;
}

TEST(RendererSecondaryLightingHardware, DirectWorkAndDisplayIsolation) {
    Diagnostics settings;
    auto        options = graphics::graphics_diagnostics_options();
    options.ray_counters = true;
    graphics::configure_graphics_diagnostics(options);
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    view.resize(width, height);
    auto world = test::direct_light::two_banks();
    world.sections.front().material.emission = {.125F, .25F, .5F};
    test::publish(view, world, true);

    FrameOptions frame;
    frame.path_transport = true;
    frame.primary_visibility = scene::PrimaryVisibility::SoftwareRay;
    frame.reference_bounces = frame.reference_samples = 1;
    frame.technique = Technique::RayTraced;
    frame.ambient_occlusion = frame.transmission = frame.participating_media = false;
    frame.specular_indirect = scene::SpecularIndirect::Off;
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;
    frame.direct_specular = false;
    auto draw = [&](unsigned candidates, unsigned visibility) {
        view.draw(world.camera, frame);
        auto const result = view.latest_completed_frame();
        require(result && result->frame_id == view.last_recorded_frame_id() && result->plan.executes(Stage::Reference) &&
                    result->path_samples_generated == 1,
                "Expected a new first-hit path sample");
        auto const& rays = result->ray_counters;
        require(rays.instrumented && rays.status == diagnostics::Status::Valid && !rays.overflow, "Incomplete ray counters");
        EXPECT_EQ(rays.values[15], candidates * width * height); // Path.DirectCandidates
        EXPECT_EQ(rays.values[17], visibility * width * height); // Path.DirectVisibilityQueries
        EXPECT_EQ(rays.values[1], visibility * width * height);  // Ray.AnyHitQueries
        return view.capture_linear();
    };
    // Exhaustive iteration visits the inert directional slot before the
    // 32 point lights. Only real light samples can issue visibility rays.
    constexpr unsigned candidates = 1U + 32U;
    auto const         combined = draw(candidates, 32);
    frame.surface_emission = false;
    auto const shadowed = draw(candidates, 32);
    frame.technique = Technique::Off;
    auto const open = draw(candidates, 0);
    frame.direct_diffuse = false;
    frame.surface_emission = true;
    auto const emitted = draw(0, 0);
    frame.surface_emission = false;
    auto const black = draw(0, 0);

    // Both banks subtend the same angles at the center. The blocker hides
    // the bank with twice the intensity. Bound the small off-axis variation
    // across the 2 cm orthographic footprint independently of the BSDF.
    constexpr std::array emission{.125F, .25F, .5F};
    for (unsigned i = 0; i < width * height; ++i) {
        for (unsigned c = 0; c < 3; ++c) {
            unsigned const j = 4 * i + c;
            ASSERT_EQ(black.pixels[j], 0.F);
            ASSERT_EQ(emitted.pixels[j], emission[c]);
            ASSERT_GT(shadowed.pixels[j], 0.F);
            ASSERT_NEAR(open.pixels[j] / shadowed.pixels[j], 3.F, .08F);
            ASSERT_NEAR(combined.pixels[j], shadowed.pixels[j] + emission[c], .0001F);
        }
    }

    // A pure conductor admits direct specular alone. Switching on the
    // diffuse evaluator must neither double the light loop nor add energy.
    world.sections.front().material.metallic = 1;
    world.sections.front().material.roughness = 1;
    world.sections.front().material.specular_factor = 1;
    test::publish(view, world, true);
    frame.direct_specular = true;
    auto const specular = draw(candidates, 0);
    EXPECT_GT(specular.pixels[0], 0.F);
    frame.direct_diffuse = true;
    EXPECT_EQ(mae(draw(candidates, 0), specular), 0.);
    frame.direct_specular = false;
    EXPECT_EQ(mae(draw(candidates, 0), black), 0.);

    frame.path_transport = false;
    frame.primary_visibility = scene::PrimaryVisibility::Raster;
    frame.direct_diffuse = frame.surface_emission = true;
    frame.exposure_ev = -4;
    view.draw(world.camera, frame);
    auto const linear = view.capture_linear();
    auto const dim = view.capture();
    frame.exposure_ev = 1;
    view.draw(world.camera, frame);
    EXPECT_TRUE(view.capture() != dim);
    EXPECT_EQ(mae(view.capture_linear(), linear), 0.);
}

TEST(RendererSecondaryLightingHardware, DepthPredictionAndGlossyHitsShareOneRecording) {
    Diagnostics      settings;
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    view.resize(width, height);
    auto world = test::mixed::two_rooms();
    test::publish(view, world, true);
    auto frame = lighting(false, true);
    frame.gpu_frustum_culling = frame.gpu_occlusion_culling = true;
    frame.depth_prediction = DepthPrediction::Measure;
    frame.secondary = {.entries = capacity, .measure = true};

    // The first frame supplies the depth pyramid. Only the next recording
    // needs both the saved indirect arguments and the secondary hit table.
    view.draw(world.camera, frame);
    ASSERT_EQ(view.frame_plan().effective.depth_prediction, DepthPrediction::Off);
    ASSERT_GT(view.capture_secondary().glossy.queries, 0U);
    view.draw(world.camera, frame);
    auto const completed = view.latest_completed_frame();
    ASSERT_TRUE(completed && completed->frame_id == view.last_recorded_frame_id());
    ASSERT_EQ(completed->plan.effective.depth_prediction, DepthPrediction::Measure);
    ASSERT_EQ(completed->plan.effective.secondary, frame.secondary);
    EXPECT_GT(view.capture_depth_prediction().final_visible, 0U);
    EXPECT_GT(view.capture_secondary().glossy.lookups, 0U);
}

TEST(RendererSecondaryLightingHardware, ExactHitsExpireAcrossChangesAndPressure) {
    Diagnostics      settings;
    graphics::Device device(test::validation());
    Pair             views(device);
    auto             world = test::mixed::two_rooms();
    // The path fixture's one-sided lamp faces the receiver. This single-hit
    // mirror test must also see emission on the side facing the doorway.
    world.sections[3].material.double_sided = true;
    sky(world, .1F);
    // The thin wall is outside the camera and crosses the mirror's view of
    // the emitter. Both sides of the wall are sampled by world probes.
    auto& wall = world.sections.emplace_back(test::section(200));
    test::set_scale(wall, {.015F, 4.F, 3.8F});
    test::set_translation(wall, {4.7F, 4.F, 0});
    wall.material.base_color = {.02F, .025F, .04F};
    views.publish(world);
    auto const& camera = world.camera;
    auto        frame = lighting();
    auto const  cold = compare(views, camera, frame);
    auto const  warm = compare(views, camera, frame);
    auto const  aged = compare(views, camera, frame);
    ASSERT_FALSE(cold.events.previous_valid);
    ASSERT_TRUE(warm.events.previous_valid);
    EXPECT_GT(warm.events.glossy.reused, 0U);
    EXPECT_GT(cold.events.diffuse.queries, 0U);
    EXPECT_GT(cold.events.diffuse.misses, 0U);
    EXPECT_GT(cold.events.glossy.stored, 0U);
    EXPECT_LE(warm.events.glossy.reused + aged.events.glossy.reused, warm.events.glossy.acquired);
    EXPECT_EQ(cold.events.device_bytes, 2ULL * (64ULL + 68ULL * capacity) + 512ULL * probe_ray_count * 16ULL);
    EXPECT_EQ(cold.events.reset_bytes, 64U + 4U * capacity);
    std::cout << "Secondary cold/warm diffuse_queries=" << warm.events.diffuse.queries << " diffuse_hits=" << warm.events.diffuse.acquired
              << " diffuse_reuse=" << warm.events.diffuse.reused << " glossy_queries=" << warm.events.glossy.queries
              << " glossy_hits=" << warm.events.glossy.acquired << " glossy_reuse=" << warm.events.glossy.reused
              << " next_reuse=" << aged.events.glossy.reused << " table_B=" << cold.events.device_bytes - 512ULL * probe_ray_count * 16ULL
              << " reset_B=" << cold.events.reset_bytes << '\n';

    test::set_translation(wall, {4.7F, 0, 0});
    views.publish(world);
    EXPECT_THROW(static_cast<void>(views.table.capture_secondary()), std::logic_error);
    auto const blocked = compare(views, camera, frame);
    EXPECT_FALSE(blocked.events.previous_valid);
    EXPECT_GT(mae(warm.reflections, blocked.reflections), 1.e-4);
    // Skip an intervening scene revision, including a change on the same
    // primitive. No shading from the opposite side or old material may leak.
    wall.material.base_color = {.05F, .8F, .15F};
    views.publish(world);
    test::set_translation(wall, {4.7F, 4.F, 0});
    views.publish(world);
    auto const reopened = compare(views, camera, frame);
    EXPECT_FALSE(reopened.events.previous_valid);
    EXPECT_EQ(mae(warm.reflections, reopened.reflections), 0.);
    world.sections[3].material.emission_strength = 0;
    views.publish(world);
    auto const dark = compare(views, camera, frame);
    EXPECT_FALSE(dark.events.previous_valid);
    EXPECT_GT(mae(reopened.reflections, dark.reflections), 1.e-5);
    sky(world, .9F);
    views.publish(world);
    auto const clouds = compare(views, camera, frame);
    EXPECT_FALSE(clouds.events.previous_valid);
    EXPECT_GT(mae(dark.lighting, clouds.lighting), 1.e-6);
    std::cout << "Secondary edits RGB MAE wall=" << mae(warm.reflections, blocked.reflections)
              << " lamp=" << mae(reopened.reflections, dark.reflections) << " sky=" << mae(dark.lighting, clouds.lighting) << '\n';

    auto const diffuse = compare(views, camera, lighting(true, false));
    EXPECT_EQ(diffuse.events.glossy.queries, 0U);
    EXPECT_GT(diffuse.events.diffuse.acquired, 0U);
    auto const glossy = lighting(false, true);
    auto const one = compare(views, camera, glossy, 1U);
    EXPECT_EQ(one.events.diffuse.queries, 0U);
    EXPECT_GT(one.events.glossy.collisions, 0U);
    auto const contested = compare(views, camera, glossy, 1U);
    EXPECT_GT(contested.events.glossy.mismatches, 0U);
    EXPECT_LE(contested.events.glossy.reused, 1U);
    auto shifted = camera;
    shifted.position.y += .02F;
    auto const changed = compare(views, shifted, glossy, 1U);
    EXPECT_TRUE(changed.events.previous_valid);
    EXPECT_EQ(changed.events.glossy.reused, 0U);
    views.table.reset_surface_history();
    views.full.reset_surface_history();
    EXPECT_FALSE(compare(views, camera, glossy, 1U).events.previous_valid);

    auto pressure = glossy;
    pressure.secondary = {.entries = capacity, .measure = true};
    device.set_optional_resources_enabled(false);
    views.table.draw(camera, pressure);
    device.set_optional_resources_enabled(true);
    EXPECT_FALSE(views.table.frame_plan().effective.secondary.active());
    EXPECT_EQ(views.table.frame_plan().effective.specular_indirect, scene::SpecularIndirect::RayTraced);
    EXPECT_EQ(mae(views.table.capture_linear(), one.lighting), 0.);
    EXPECT_FALSE(compare(views, camera, glossy).events.previous_valid);
}

struct TimedSweep {
    std::vector<double> total, probes, reflections;
    std::vector<Image>  frames;
    void append(Renderer& view) {
        auto const completed = view.latest_completed_frame();
        require(completed && completed->frame_id == view.last_recorded_frame_id(), "Missing timed indirect frame");
        auto const  cost = test::frame_cost(*completed);
        auto const& work = completed->plan.indirect;
        require(work.probe_updates == refresh && work.reflection_slots == width * height &&
                    work.probe_queries + work.reflection_slots == budget,
                "Indirect work changed across the timed sweep");
        total.push_back(cost.total_ms);
        probes.push_back(cost.pass_ms[static_cast<unsigned>(Stage::Probes)]);
        reflections.push_back(cost.pass_ms[static_cast<unsigned>(Stage::Reflections)]);
        frames.push_back(view.capture_linear());
    }
    unsigned complete(double deadline) const {
        double   elapsed = 0;
        unsigned count = 0;
        for (auto ms : total) {
            elapsed += ms;
            if (elapsed > deadline) {
                break;
            }
            ++count;
        }
        return count;
    }

    void report(unsigned slots, double deadline, Image const& settled) const {
        auto const count = complete(deadline);
        require(count > 0U, "No completed frames in shared time budget");
        double temporal = 0;
        for (unsigned i = 1; i < frames.size(); ++i) {
            temporal += mae(frames[i], frames[i - 1]);
        }
        std::cout << "Secondary sweep slots=" << slots << " n=" << total.size() << " budget=" << budget
                  << " p50_ms=" << test::percentile(total, .5) << " p95_ms=" << test::percentile(total, .95)
                  << " probe_p50_ms=" << test::percentile(probes, .5) << " glossy_p50_ms=" << test::percentile(reflections, .5)
                  << " cold_mae=" << mae(frames.front(), settled) << " half_mae=" << mae(frames[frames.size() / 2U - 1U], settled)
                  << " final_mae=" << mae(frames.back(), settled) << " frame_delta=" << temporal / double(frames.size() - 1U)
                  << " shared_ms=" << deadline << " frames=" << count << " time_matched_mae=" << mae(frames[count - 1U], settled) << '\n';
    }
};

TEST(RendererSecondaryLightingHardware, MatchRayAndTimeBudgets) {
    Diagnostics      settings;
    graphics::Device device(test::validation());
    if (!device.timestamp_frequency()) {
        GTEST_SKIP() << "Direct queue GPU timestamps unavailable.";
    }
    Pair views(device);
    auto world = test::mixed::two_rooms();
    sky(world, .45F);
    views.publish(world);
    auto frame = lighting();
    auto table = frame;
    table.secondary.entries = capacity;
    // Warm both PSOs, then invalidate both atlases with the same lighting
    // change. Each refresh visits a new set of 32 of the 512 probe cells.
    for (unsigned i = 0; i < 4U; ++i) {
        views.full.draw(world.camera, frame);
        views.table.draw(world.camera, table);
    }
    sky(world, .7F);
    views.publish(world);
    TimedSweep fresh, cached;
    for (unsigned i = 0; i < 512U / refresh; ++i) {
        auto a = [&] {
            views.full.draw(world.camera, frame);
            fresh.append(views.full);
        };
        auto b = [&] {
            views.table.draw(world.camera, table);
            require(views.table.frame_plan().effective.secondary == table.secondary, "Expected uninstrumented table");
            cached.append(views.table);
        };
        if (i % 2U) {
            b();
            a();
        } else {
            a();
            b();
        }
        EXPECT_EQ(mae(fresh.frames.back(), cached.frames.back()), 0.) << i;
    }
    ASSERT_FALSE(views.full.probes_pending());
    ASSERT_FALSE(views.table.probes_pending());
    // Each prefix starts cold. Use half the quicker complete sweep as a
    // common deadline, with no interpolation or partial-frame credit.
    auto const   sum = [](auto const& values) { return std::accumulate(values.begin(), values.end(), 0.); };
    double const deadline = .5 * std::min(sum(fresh.total), sum(cached.total));
    fresh.report(0, deadline, fresh.frames.back());
    cached.report(capacity, deadline, fresh.frames.back());
    // A settled camera isolates the remaining glossy lookups and reset.
    std::array<std::vector<double>, 2> steady, glossy;
    for (unsigned i = 0; i < 32U; ++i) {
        for (unsigned arm : {i % 2U, 1U - i % 2U}) {
            auto& target = arm ? views.table : views.full;
            target.draw(world.camera, arm ? table : frame);
            auto const completed = target.latest_completed_frame();
            ASSERT_TRUE(completed && !completed->plan.indirect.probe_queries);
            auto const cost = test::frame_cost(*completed);
            steady[arm].push_back(cost.total_ms);
            glossy[arm].push_back(cost.pass_ms[static_cast<unsigned>(Stage::Reflections)]);
        }
    }
    for (auto arm : {0U, 1U}) {
        std::cout << "Secondary settled slots=" << (arm ? capacity : 0U) << " n=" << steady[arm].size()
                  << " p50_ms=" << test::percentile(steady[arm], .5) << " p95_ms=" << test::percentile(steady[arm], .95)
                  << " glossy_p50_ms=" << test::percentile(glossy[arm], .5) << '\n';
    }
    EXPECT_EQ(mae(views.full.capture_linear(), views.table.capture_linear()), 0.);
}
} // namespace
