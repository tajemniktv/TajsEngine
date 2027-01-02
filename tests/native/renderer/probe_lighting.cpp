#include "tests/support/graphics.h"
#include "engine/graphics/diagnostics/options.h"
#include "engine/renderer/frame/capture_refinement.h"
#include "tests/support/render_fixture.h"

#include <array>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace tajs;

constexpr unsigned width = 96U;
constexpr unsigned height = 64U;

using tajs::test::require;

double energy(platform::LinearImage const& image) {
    double sum = 0;
    require(image.width == width && image.height == height && image.pixels.size() == width * height * 4U,
            "Probe readback must contain the expected RGBA viewport.");
    for (std::size_t index = 0U; index < image.pixels.size(); ++index) {
        float const value = image.pixels[index];
        require(std::isfinite(value) && value >= 0.0F, "Partially updated and completed probe lighting must stay finite and nonnegative.");
        if (index % 4U != 3U) {
            sum += value;
        }
    }
    return sum;
}

void same_image(platform::LinearImage const& actual, platform::LinearImage const& expected, std::string_view reason) {
    static_cast<void>(energy(actual));
    static_cast<void>(energy(expected));
    test::require_close_images(
        actual, expected, 4, [](float left, float right) { return 0.00002F * (1.0F + std::max(left, right)); }, reason);
}

scene::RenderWorldSnapshot fixture() {
    scene::RenderWorldSnapshot world;
    world.camera.position = {};
    world.camera.far_distance_m = 30.0F;
    world.sections.push_back(test::section(1U));
    auto& receiver = world.sections.back();
    test::set_scale(receiver, {4.0F, 4.0F, 0.1F});
    test::set_translation(receiver, {0.0F, 0.0F, 2.0F});
    receiver.casts_shadows = false;
    receiver.material.roughness = 0.8F;
    world.sections.push_back(test::section(2U));
    auto& emitter = world.sections.back();
    test::set_scale(emitter, {6.0F, 6.0F, 0.1F});
    test::set_translation(emitter, {0.0F, 0.0F, -2.0F});
    emitter.casts_shadows = false;
    emitter.material.emission = {0.8F, 0.5F, 0.25F};
    return world;
}

renderer::FrameOptions options() {
    renderer::FrameOptions frame;
    frame.technique = renderer::Technique::RayTraced;
    frame.ambient_occlusion = false;
    frame.diffuse_indirect = scene::DiffuseIndirect::Probes;
    frame.probe_spacing = 1.0F;
    frame.probe_radius = 4.0F;
    frame.probe_updates_per_frame = 64U;
    return frame;
}

unsigned finish(renderer::Renderer& viewer, scene::Camera const& camera, renderer::FrameOptions const& frame) {
    unsigned frames = 0U;
    while (viewer.probes_pending() != 0U || viewer.temporal_pending()) {
        viewer.draw(camera, frame);
        require(++frames < 40U, "A bounded cache and temporal history must finish refining.");
    }
    return frames;
}

platform::LinearImage fresh_image(graphics::Device& device, std::filesystem::path const& assets, scene::RenderWorldSnapshot const& world,
                                  scene::Camera const& camera, renderer::FrameOptions frame) {
    renderer::Renderer fresh(device, assets);
    fresh.resize(width, height);
    static_cast<void>(test::publish(fresh, world, true));
    frame.probe_updates_per_frame = 512U;
    fresh.draw(camera, frame);
    require(fresh.probes_pending() == 0U, "A full batch must converge the fresh neighborhood in one frame.");
    static_cast<void>(finish(fresh, camera, frame));
    return fresh.capture_linear(frame.output);
}

void check_warm_edits(graphics::Device& device, std::filesystem::path const& assets, renderer::Renderer& viewer,
                      scene::RenderWorldSnapshot& world, renderer::FrameOptions frame) {
    frame.output = renderer::Output::ProbeDiffuse;
    auto const check_full = [&](std::string_view const reason) {
        static_cast<void>(test::publish(viewer, world, true));
        viewer.draw(world.camera, frame);
        require(viewer.probes_pending() == 448U, "A global radiance edit must invalidate every cell before its first bounded batch.");
        static_cast<void>(finish(viewer, world.camera, frame));
        same_image(viewer.capture_linear(frame.output), fresh_image(device, assets, world, world.camera, frame), reason);
    };

    auto const before_material = viewer.capture_linear(frame.output);
    world.sections[1U].material.emission = {3.0F, 0.15F, 0.05F};
    check_full("A warm material edit must match a fresh renderer.");
    auto const material_revision = viewer.world_revision();
    auto const material = viewer.world_changes().lookup(material_revision);
    ASSERT_TRUE(material);
    EXPECT_TRUE(material->materials);
    EXPECT_FALSE(material->geometry);
    EXPECT_FALSE(material->casters);
    test::publish(viewer, world, true);
    EXPECT_EQ(viewer.world_revision(), material_revision);
    // Even an unchanged world has a new publication. Its probe atlas can be
    // retained, but a raw capture must belong to a draw of that publication.
    EXPECT_THROW(static_cast<void>(viewer.capture_linear(frame.output)), std::logic_error);
    viewer.draw(world.camera, frame);
    EXPECT_FALSE(viewer.frame_plan().executes(renderer::Stage::Probes));
    EXPECT_EQ(viewer.frame_plan().indirect.retained_cells, 512U);
    require(std::abs(energy(viewer.capture_linear(frame.output)) - energy(before_material)) > 0.01,
            "The probe fixture must respond to the edited offscreen emitter.");

    // Skip a revision while the view is away from the probe provider.
    test::set_translation(world.sections[1U], {0.0F, 0.0F, -1.75F});
    test::publish(viewer, world, true);
    test::set_translation(world.sections[1U], {0.0F, 0.0F, -1.5F});
    static_cast<void>(test::publish(viewer, world, true));
    viewer.draw(world.camera, frame);
    auto const skipped = viewer.world_changes().since(material_revision, scene::ChangeConsumer::Probes);
    EXPECT_FALSE(skipped.full);
    EXPECT_EQ(skipped.count, 4U);
    std::cout << "Probe cells reused after skipped publication: " << 448U - viewer.probes_pending() << " of 512\n";
    require(viewer.probes_pending() > 0U && viewer.probes_pending() < 448U,
            "A bounded noncaster edit must preserve unaffected cells while refreshing the before-and-after influence.");
    static_cast<void>(finish(viewer, world.camera, frame));
    same_image(viewer.capture_linear(frame.output), fresh_image(device, assets, world, world.camera, frame),
               "Bounded warm geometry invalidation must match a fresh renderer.");

    auto const previous = viewer.world_revision();
    for (unsigned i = 0; i < scene::WorldChangeHistory::depth; ++i) {
        test::set_translation(world.sections[1U], {0, 0, -1.6F - static_cast<float>(i) * .01F});
        test::publish(viewer, world, true);
    }
    test::set_translation(world.sections[1U], {0, 0, -1.5F});
    check_full("After journal overflow a stale probe view must match a fresh renderer.");
    EXPECT_TRUE(viewer.world_changes().since(previous, scene::ChangeConsumer::Probes).full);
    world.lights = test::world().lights;
    world.lights.front().properties.color = {1.0F, 1.0F, 1.0F};
    world.lights.front().properties.intensity = 4.0F;
    world.lights.front().properties.direction = {-0.2F, 0.4F, -1.0F};
    world.lights.front().properties.shadows = true;
    world.sections[1U].casts_shadows = true;
    check_full("Changing light and caster settings must match a fresh renderer.");
    auto const lighting = viewer.world_changes().lookup(viewer.world_revision());
    ASSERT_TRUE(lighting);
    EXPECT_TRUE(lighting->lights);
    EXPECT_TRUE(lighting->casters);
    test::set_translation(world.sections[1U], {0.25F, 0.0F, -1.5F});
    check_full("A moved directional-light shadow caster must invalidate unbounded probe influence.");

    world.environment.strength = 0.4F;
    check_full("A warm environment edit must match a fresh renderer.");
}

void run(std::filesystem::path const& assets, graphics::ValidationMode const validation) {
    graphics::Device   device(validation);
    renderer::Renderer viewer(device, assets);
    viewer.resize(width, height);
    auto world = fixture();
    auto frame = options();
    static_cast<void>(test::publish(viewer, world, true));

    frame.diffuse_indirect = scene::DiffuseIndirect::Environment;
    viewer.draw(world.camera, frame);
    auto const environment_fallback = viewer.capture_linear();
    require(energy(environment_fallback) > 0.01, "The fixture must have visible environment illumination.");
    frame.diffuse_indirect = scene::DiffuseIndirect::Probes;
    // A canceled command list must not publish the fully refreshed atlas,
    // a camera surface or an image that was never submitted to the GPU.
    auto canceled = frame;
    canceled.probe_updates_per_frame = 512U;
    canceled.temporal_antialiasing = true;
    viewer.prepare(world.camera, canceled);
    static_cast<void>(device.begin());
    viewer.record(world.camera, canceled);
    device.cancel_recording();
    EXPECT_EQ(viewer.frame_plan().indirect.probe_updates, 512U);
    EXPECT_EQ(viewer.preview_texture().resource, nullptr);
    EXPECT_THROW(static_cast<void>(viewer.capture_linear()), std::logic_error);

    frame.probe_updates_per_frame = 1U;
    viewer.draw(world.camera, frame);
    EXPECT_FALSE(viewer.frame_plan().previous_surface_available);
    EXPECT_EQ(viewer.frame_plan().indirect.probe_updates, 1U);
    require(viewer.probes_pending() == 511U, "The first one-cell GPU batch must leave the other cells pending.");
    same_image(viewer.capture_linear(), environment_fallback,
               "A visible surface with no written neighboring probes must retain its environment diffuse.");

    frame.probe_updates_per_frame = 64U;
    require(finish(viewer, world.camera, frame) == 8U, "The remaining 511 cells must converge in eight 64-cell frames.");
    frame.output = renderer::Output::ProbeDiffuse;
    viewer.draw(world.camera, frame);
    require(!viewer.frame_plan().executes(renderer::Stage::Probes) && viewer.probes_pending() == 0U,
            "A static completed grid must reuse its atlas without another update draw.");
    require(energy(viewer.capture_linear(frame.output)) > 0.01, "The fixture must produce measurable diffuse probe radiance.");
    same_image(viewer.capture_linear(frame.output), fresh_image(device, assets, world, world.camera, frame),
               "Incremental GPU updates must converge to the same radiance as a full batch.");

    auto masked = frame;
    masked.direct_diffuse = masked.direct_specular = masked.transmission = false;
    viewer.draw(world.camera, masked);
    EXPECT_EQ(viewer.frame_plan().indirect.retained_cells, 512U);
    EXPECT_EQ(viewer.frame_plan().indirect.probe_queries, 0U);
    same_image(viewer.capture_linear(masked.output), fresh_image(device, assets, world, world.camera, masked),
               "Camera lobe changes must preserve probe radiance and cached work.");
    auto other = frame;
    other.output = renderer::Output::Lighting;
    other.diffuse_indirect = scene::DiffuseIndirect::Off;
    other.environment_lighting = false;
    viewer.draw(world.camera, other);
    EXPECT_FALSE(viewer.frame_plan().uses_probes);
    viewer.draw(world.camera, frame);
    EXPECT_EQ(viewer.frame_plan().indirect.probe_queries, 0U);
    EXPECT_EQ(viewer.frame_plan().indirect.retained_cells, 512U);
    // Applying that edit to the probe consumer must still discard the old atlas.
    viewer.draw(world.camera, other);
    frame.environment_lighting = false;
    viewer.draw(world.camera, frame);
    EXPECT_EQ(viewer.probes_pending(), 448U);
    frame.environment_lighting = true;
    viewer.draw(world.camera, frame);
    EXPECT_EQ(viewer.probes_pending(), 448U);
    static_cast<void>(finish(viewer, world.camera, frame));
    check_warm_edits(device, assets, viewer, world, frame);

    scene::Camera moved = world.camera;
    moved.position.x = 2.0F;
    viewer.draw(moved, frame);
    require(viewer.probes_pending() == 64U, "A two-cell camera move must refresh 128 cells in two bounded batches.");
    require(finish(viewer, moved, frame) == 1U, "The second moving-grid batch must complete the entering cells.");
    same_image(viewer.capture_linear(frame.output), fresh_image(device, assets, world, moved, frame),
               "A rolling camera cache must match freshly sampled world cells.");

    scene::Camera distant = moved;
    distant.position.x = 100.0F;
    viewer.draw(distant, frame);
    require(viewer.probes_pending() == 448U, "A distant view must start a separate neighborhood.");
    static_cast<void>(finish(viewer, distant, frame));
    viewer.draw(moved, frame);
    require(viewer.probes_pending() == 0U && !viewer.frame_plan().executes(renderer::Stage::Probes),
            "Returning to the retained neighborhood must not retrace unchanged lighting.");
    same_image(viewer.capture_linear(frame.output), fresh_image(device, assets, world, moved, frame),
               "A reused second-neighborhood atlas must preserve the correct world coordinates.");

    // The temporal sequence starts from the final cache update, not older incomplete GI.
    world.environment.strength = 0.7F;
    static_cast<void>(test::publish(viewer, world, true));
    frame.output = renderer::Output::Lighting;
    frame.temporal_antialiasing = true;
    viewer.draw(moved, frame);
    static_cast<void>(finish(viewer, moved, frame));
    same_image(viewer.capture_linear(), fresh_image(device, assets, world, moved, frame),
               "Completed temporal lighting after a warm edit must match a fresh renderer.");

    frame.temporal_antialiasing = false;
    distant.position.x = 200.0F;
    viewer.draw(distant, frame);
    require(viewer.probes_pending() != 0U, "A new neighborhood must have work before probes are disabled.");
    frame.diffuse_indirect = scene::DiffuseIndirect::Environment;
    viewer.draw(distant, frame);
    require(viewer.probes_pending() == 0U, "An inactive provider must not keep the host's refinement loop alive.");
    std::cout << "Incremental GPU probes and warm/fresh radiance equivalence passed.\n";
}
TEST(RendererProbeLightingGpu, AdmissionPreservesTheRequestAndRetriesOnlyNeededProducts) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(width, height);
    auto const world = fixture();
    static_cast<void>(test::publish(viewer, world, true));

    auto baseline = options();
    baseline.diffuse_indirect = scene::DiffuseIndirect::Environment;
    baseline.ambient_occlusion = true;
    viewer.draw(world.camera, baseline);
    auto const reference = viewer.capture_linear();
    auto const indirect_bytes = [&] {
        return device.gpu_memory_snapshot().subsystem(graphics::MemorySubsystem::IndirectLighting).allocated_bytes;
    };
    auto const initial_bytes = indirect_bytes();
    auto const initial_denials = device.gpu_memory_snapshot().admission.denials;
    device.set_optional_resources_enabled(false);
    auto frame = baseline;
    frame.diffuse_indirect = scene::DiffuseIndirect::Probes;
    frame.specular_indirect = scene::SpecularIndirect::RayTraced;
    frame.secondary.entries = 256U;
    frame.indirect_debug = IndirectDebug::DiffuseWeights;
    viewer.draw(world.camera, frame);
    auto const& unavailable = viewer.frame_plan();
    EXPECT_FALSE(unavailable.available());
    EXPECT_FALSE(unavailable.uses_probes);
    EXPECT_FALSE(unavailable.pass(Stage::Lighting).required);
    EXPECT_EQ(viewer.probes_pending(), 0U);
    EXPECT_EQ(indirect_bytes(), initial_bytes);
    EXPECT_EQ(device.gpu_memory_snapshot().admission.denials, initial_denials + 1U);

    frame.indirect_debug = IndirectDebug::None;
    viewer.draw(world.camera, frame);
    auto const& denied = viewer.frame_plan();
    EXPECT_TRUE(denied.available());
    EXPECT_TRUE(denied.capabilities.probe_atlas_supported);
    EXPECT_FALSE(denied.availability.probe_atlas_supported);
    EXPECT_TRUE(denied.availability.screen_diffuse_supported);
    EXPECT_FALSE(denied.availability.specular_response_supported);
    EXPECT_EQ(denied.requested.diffuse_indirect, scene::DiffuseIndirect::Probes);
    EXPECT_EQ(denied.requested.specular_indirect, scene::SpecularIndirect::RayTraced);
    EXPECT_EQ(denied.diffuse.fallback, FrameFallback::ProbeAtlasUnavailable);
    EXPECT_EQ(denied.specular.fallback, FrameFallback::SpecularResponseUnavailable);
    EXPECT_TRUE(denied.executes(Stage::Occlusion));
    EXPECT_FALSE(denied.executes(Stage::Probes));
    EXPECT_FALSE(denied.executes(Stage::Reflections));
    EXPECT_FALSE(denied.effective.secondary.active());
    EXPECT_EQ(indirect_bytes(), initial_bytes);
    // Only the probe atlas and specular response are requested in Final.
    // The failed diagnostics request above accounts for the first denial.
    EXPECT_EQ(device.gpu_memory_snapshot().admission.denials, initial_denials + 3U);
    same_image(viewer.capture_linear(), reference, "Independent denials must match the environment and AO fallback.");

    device.set_optional_resources_enabled(true);
    viewer.draw(world.camera, frame);
    auto const& recovered = viewer.frame_plan();
    EXPECT_EQ(recovered.diffuse.effective, FrameProvider::DiffuseProbes);
    EXPECT_EQ(recovered.specular.effective, FrameProvider::RayTracedReflections);
    EXPECT_TRUE(recovered.executes(Stage::Probes));
    EXPECT_TRUE(recovered.executes(Stage::Reflections));
    EXPECT_FALSE(recovered.executes(Stage::Occlusion));
    EXPECT_GT(indirect_bytes(), initial_bytes);
    EXPECT_EQ(recovered.indirect.probe_updates, frame.probe_updates_per_frame);
}

TEST(RendererProbeLightingGpu, SecondaryLampOutsideCameraClusters) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    view.resize(width, height);
    auto  world = fixture();
    auto& mirror = world.sections[0].material;
    mirror.metallic = 1;
    mirror.roughness = .1F;
    auto& wall = world.sections[1].material;
    wall.emission = {};
    wall.base_color = {1, 0, 0};
    wall.specular_factor = wall.metallic = 0;
    world.environment.strength = 0;
    auto& lamp = world.lights.emplace_back();
    lamp.entity = 3;
    lamp.kind = scene::LightKind::Point;
    lamp.position = {0, 0, -1};
    lamp.properties.intensity = 8;
    lamp.properties.range = 1.8F;
    lamp.properties.color = {1, 1, 1};
    lamp.properties.shadows = true;
    auto frame = options();
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;
    frame.specular_indirect = scene::SpecularIndirect::RayTraced;
    frame.indirect_debug = IndirectDebug::SpecularRadiance;
    frame.temporal_antialiasing = false;
    static_cast<void>(test::publish(view, world, true));
    auto draw = [&](AnalyticLightSelection selection) {
        frame.light_selection = selection;
        view.reset_surface_history();
        view.draw(world.camera, frame, FrameExecution::Wait);
        return view.capture_linear();
    };
    auto const truth = draw(AnalyticLightSelection::None);
    ASSERT_FALSE(view.frame_plan().executes(Stage::ReceiverLights));
    size_t const center = 4 * (width * (height / 2) + width / 2);
    ASSERT_GT(truth.pixels.at(center), .01F);
    EXPECT_EQ(truth.pixels.at(center + 1), 0.F);
    auto const clustered = draw(AnalyticLightSelection::ReceiverClusters);
    if (!view.frame_plan().availability.receiver_lists_supported)
        GTEST_SKIP() << "Receiver lists unavailable.";
    ASSERT_TRUE(view.frame_plan().executes(Stage::ReceiverLights));
    auto const ids = view.capture_surface_ids();
    EXPECT_EQ(std::ranges::count(ids.pixels, 2U), 0);
    auto const lists = view.capture_receiver_lights();
    ASSERT_EQ(lists.size(), (width / 8) * (height / 8) * 16);
    for (size_t i = 0; i < lists.size(); i += 16)
        EXPECT_EQ(lists[i], 0U);
    same_image(clustered, truth, "An empty primary light list cannot prune the secondary lamp.");
    lamp.properties.intensity = 0;
    static_cast<void>(test::publish(view, world, true));
    EXPECT_EQ(energy(draw(AnalyticLightSelection::ReceiverClusters)), 0.);
}

TEST(RendererProbeLightingGpu, SparseReflectionsRetainOnlyUnchangedReceivers) {
    using namespace renderer;
    graphics::Device device(test::validation());
    auto const       assets = test::shader_assets();
    auto             world = fixture();
    world.sections[0].material.roughness = .2F;
    world.sections[0].material.metallic = .9F;
    auto frame = options();
    frame.diffuse_indirect = scene::DiffuseIndirect::Environment;
    frame.temporal_antialiasing = false;
    frame.specular_indirect = scene::SpecularIndirect::RayTraced;
    frame.indirect_debug = IndirectDebug::SpecularRadiance;
    auto const expected = fresh_image(device, assets, world, world.camera, frame);
    ASSERT_GT(energy(expected), 1.0);
    Renderer viewer(device, assets);
    viewer.resize(width, height);
    static_cast<void>(test::publish(viewer, world, true));
    frame.indirect_ray_budget = width * height / 4U;
    auto draw = [&]() {
        viewer.draw(world.camera, frame, FrameExecution::Wait);
        return viewer.frame_plan().indirect;
    };
    CaptureRefinement frozen(frame);
    for (unsigned index = 0; index < 8; ++index) {
        auto const work = draw();
        ASSERT_TRUE(work.accumulates_reflections);
        EXPECT_EQ(frozen.complete(viewer), index >= 3U);
        ASSERT_EQ(work.reflection_slots, frame.indirect_ray_budget);
        EXPECT_EQ(work.reflection_retained, std::min(index, 3U) * frame.indirect_ray_budget);
        EXPECT_EQ(work.oldest_reflection_frames, std::min(index, 3U));
        if (index >= 3U) {
            same_image(viewer.capture_linear(), expected, "A stationary unjittered mirror must stay settled after one budget cycle.");
        }
    }
    frame.exposure_ev += 1.F;
    frame.probe_radius *= .5F;
    frame.reference_bounces += 1U;
    EXPECT_EQ(draw().reflection_retained, 3U * frame.indirect_ray_budget);
    same_image(viewer.capture_linear(), expected, "Display and inactive provider edits must preserve static reflection samples.");
    frame.surface_emission = frame.visible_background = false;
    frame.ambient_occlusion = true;
    EXPECT_EQ(draw().reflection_retained, 3U * frame.indirect_ray_budget);
    same_image(viewer.capture_linear(), expected, "Camera-only controls must preserve the world reflection source.");
    frame.direct_specular = false;
    EXPECT_EQ(draw().reflection_retained, 3U * frame.indirect_ray_budget);
    same_image(viewer.capture_linear(), expected, "A camera specular switch must preserve the secondary response.");
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;
    EXPECT_EQ(draw().reflection_retained, 3U * frame.indirect_ray_budget);
    same_image(viewer.capture_linear(), expected, "Camera indirect diffuse must not change a reflected diffuse hit.");
    frame.diffuse_indirect = scene::DiffuseIndirect::Environment;
    frame.direct_specular = frame.surface_emission = frame.visible_background = true;
    frame.ambient_occlusion = false;
    EXPECT_EQ(draw().reflection_retained, 3U * frame.indirect_ray_budget);
    frame.reflection_range *= .5F;
    EXPECT_EQ(draw().reflection_retained, 0U);
    EXPECT_EQ(draw().reflection_retained, frame.indirect_ray_budget);
    world.camera.position.x += .25F;
    EXPECT_EQ(draw().reflection_retained, 0U);
    EXPECT_EQ(draw().reflection_retained, frame.indirect_ray_budget);
    world.sections[1].material.emission = {};
    static_cast<void>(test::publish(viewer, world, true));
    EXPECT_EQ(draw().reflection_retained, 0U);
    EXPECT_EQ(draw().reflection_retained, frame.indirect_ray_budget);
    frame.reflection_range *= .5F;
    EXPECT_EQ(draw().reflection_retained, 0U);
    EXPECT_EQ(draw().reflection_retained, frame.indirect_ray_budget);
    viewer.reset_surface_history();
    EXPECT_EQ(draw().reflection_retained, 0U);
    frame.indirect_debug = IndirectDebug::None;
    frame.temporal_antialiasing = true;
    EXPECT_FALSE(draw().accumulates_reflections);
    EXPECT_EQ(draw().reflection_retained, 0U);
}

TEST(RendererProbeLightingGpu, BoundedProbeAndReflectionUpdates) {
    using namespace renderer;
    struct RestoreOptions {
        graphics::GraphicsDiagnosticsOptions saved = graphics::graphics_diagnostics_options();
        ~RestoreOptions() { graphics::configure_graphics_diagnostics(saved); }
    } restore;
    graphics::Device device(test::validation());
    auto const       assets = test::shader_assets();
    if (!device.timestamp_frequency() || !restore.saved.gpu_timestamps) {
        GTEST_SKIP() << "Shared budget comparison needs direct queue timestamps";
    }
    auto const base = [] {
        auto world = fixture();
        world.sections[0].material.roughness = .38F;
        world.sections[0].material.metallic = .25F;
        world.sections[0].casts_shadows = true;
        world.lights = test::world().lights;
        auto& light = world.lights.front();
        light.properties.intensity = .4F;
        light.properties.direction = {0, 0, -1};
        return world;
    }();
    auto const sequence = [&](unsigned pose) {
        auto world = base;
        if (pose >= 1U) {
            world.lights.front().properties.direction = {.6F, 0, -.8F};
        }
        if (pose >= 2U) {
            world.sections[1].material.emission = {1.F, .3F, .1F};
        }
        if (pose == 3U) {
            world.camera.position = {0.F, 0.F, 8.F};
            world.camera.yaw = 3.14159265F;
        }
        return world;
    };
    auto frame = options();
    frame.probe_updates_per_frame = 512;
    frame.diffuse_indirect = scene::DiffuseIndirect::Probes;
    frame.specular_indirect = scene::SpecularIndirect::RayTraced;
    constexpr unsigned                   half = width * height;
    constexpr unsigned                   full = 2U * 512U * probe_ray_count;
    std::array<platform::LinearImage, 4> expected;
    for (auto budget : {full, half}) {
        frame.indirect_ray_budget = budget;
        SCOPED_TRACE(budget);
        for (auto instrument : {false, true}) {
            auto diagnostics_options = restore.saved;
            diagnostics_options.ray_counters = instrument;
            graphics::configure_graphics_diagnostics(diagnostics_options);
            Renderer viewer(device, assets);
            viewer.resize(width, height);
            double   sum_ms = 0, residual = 0;
            unsigned frames = 0, generated = 0, requests = 0, issued = 0;
            for (unsigned pose = 0; pose < expected.size(); ++pose) {
                SCOPED_TRACE(pose);
                auto world = sequence(pose);
                test::publish(viewer, world, true);
                auto const draw = [&]() {
                    viewer.draw(world.camera, frame, FrameExecution::Wait);
                    auto completed = viewer.latest_completed_frame();
                    require(completed && completed->frame_id == viewer.last_recorded_frame_id() && completed->plan.available(),
                            "Expected the completed indirect pass for this draw");
                    auto const& plan = completed->plan;
                    EXPECT_EQ(plan.diffuse.effective, FrameProvider::DiffuseProbes);
                    EXPECT_EQ(plan.effective.specular_indirect, scene::SpecularIndirect::RayTraced);
                    auto const& work = plan.indirect;
                    EXPECT_LE(work.probe_queries + work.reflection_slots, budget);
                    EXPECT_EQ(work.probe_queries, work.probe_updates * probe_ray_count);
                    generated += work.probe_queries;
                    ++frames;
                    if (instrument) {
                        require(work.reflection_queries && work.reflection_requests, "Missing instrumented reflection query counts");
                        EXPECT_LE(*work.reflection_queries, work.reflection_slots);
                        EXPECT_LE(*work.reflection_queries, *work.reflection_requests);
                        EXPECT_EQ(*work.reflection_queries, completed->ray_counters.values[0]);
                        EXPECT_FALSE(completed->ray_counters.overflow);
                        issued += *work.reflection_queries;
                        requests += *work.reflection_requests;
                    } else {
                        EXPECT_FALSE(work.reflection_queries.has_value());
                        auto const& gpu = completed->gpu;
                        require(gpu.status == diagnostics::Status::Valid && gpu.frequency && gpu.ticks.size() == stages.size() + 1U,
                                "Missing whole-frame GPU measurement");
                        sum_ms += 1000. * static_cast<double>(gpu.ticks.back() - gpu.ticks.front()) / static_cast<double>(gpu.frequency);
                    }
                    return work;
                };
                auto first = draw();
                EXPECT_EQ(first.probe_requests, 512U);
                EXPECT_EQ(first.probe_updates, budget == full ? 512U : 64U);
                EXPECT_EQ(first.retained_cells, 0U);
                auto const initial = viewer.capture_linear();
                unsigned   recovery = 0;
                while (viewer.probes_pending()) {
                    auto const pending = viewer.probes_pending();
                    auto       step = draw();
                    EXPECT_EQ(step.probe_requests, pending);
                    EXPECT_GT(step.retained_cells, 0U);
                    EXPECT_LT(viewer.probes_pending(), pending);
                    ASSERT_LT(++recovery, 8U);
                }
                CaptureRefinement frozen(frame);
                EXPECT_EQ(frozen.complete(viewer), budget == full);
                auto warm = draw();
                EXPECT_TRUE(frozen.complete(viewer));
                EXPECT_EQ(warm.retained_cells, 512U);
                EXPECT_EQ(warm.probe_queries, 0U);
                EXPECT_GT(warm.oldest_retained_frames, 0U);
                EXPECT_EQ(warm.reflection_slots, width * height);
                auto final_image = viewer.capture_linear();
                if (budget == full && !instrument) {
                    expected[pose] = final_image;
                }
                same_image(final_image, expected[pose], "Settled low and high budgets and instrumented draws must agree");
                for (std::size_t channel = 0; channel < initial.pixels.size(); ++channel) {
                    if (channel % 4U != 3U) {
                        residual += std::abs(initial.pixels[channel] - expected[pose].pixels[channel]);
                    }
                }
            }
            if (instrument) {
                EXPECT_GT(issued, 0U);
                if (budget == half) {
                    EXPECT_GT(requests, issued);
                } else {
                    EXPECT_EQ(requests, issued);
                }
                std::cout << "Indirect limit=" << budget << " frames=" << frames << " probe_rays=" << generated
                          << " reflection_requested=" << requests << " issued=" << issued << '\n';
            } else {
                EXPECT_TRUE(std::isfinite(residual));
                std::cout << "Indirect limit=" << budget << " frames=" << frames << " mean_gpu_ms=" << sum_ms / frames
                          << " settle_total_ms=" << sum_ms << " first_vs_settled_MAE=" << residual / (3. * width * height * expected.size())
                          << '\n';
            }
        }
    }
}
} // namespace

TEST(RendererProbeLightingGpu, Contracts) {
    auto validation = tajs::test::validation();
    run(tajs::test::shader_assets(), validation);
}
