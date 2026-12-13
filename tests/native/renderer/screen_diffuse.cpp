#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"

#include <array>
#include <cmath>
#include <iostream>

namespace {
using namespace tajs;
using namespace tajs::renderer;

scene::RenderWorldSnapshot corner() {
    using namespace DirectX;
    scene::RenderWorldSnapshot world;
    world.environment.strength = 0;
    auto receiver = test::section(1);
    test::set_scale(receiver, {6, 4, 0.1F});
    test::set_translation(receiver, {0, 0, 3});
    receiver.material.base_color = {0.8F, 0.8F, 0.8F};
    world.sections.push_back(receiver);
    // Both the camera and the back wall see the broad emitting face.
    auto emitter = test::section(2);
    XMStoreFloat4x4(&emitter.transform,
                    XMMatrixScaling(1.4F, 2.F, 0.05F) * XMMatrixRotationY(XMConvertToRadians(75.F)) * XMMatrixTranslation(0.85F, 0, 2.F));
    emitter.material.emission = {3, 0, 0};
    world.sections.push_back(emitter);
    return world;
}

std::array<double, 3> receiver_energy(Renderer& viewer, scene::RenderWorldSnapshot const& world, FrameOptions frame) {
    viewer.draw(world.camera, frame);
    auto const radiance = viewer.capture_linear();
    auto const ids = viewer.capture_surface_ids().pixels;
    test::require(ids.size() * 4U == radiance.pixels.size(), "SSIL coverage and linear capture must have the same size.");
    std::array<double, 3> energy{};
    unsigned              receivers = 0;
    for (std::size_t pixel = 0; pixel < ids.size(); ++pixel) {
        if (ids[pixel] != scene::EntityId{1}) {
            continue;
        }
        ++receivers;
        for (std::size_t channel = 0; channel < energy.size(); ++channel) {
            float const value = radiance.pixels[4 * pixel + channel];
            test::require(std::isfinite(value) && value >= 0.F, "SSIL radiance must remain finite and nonnegative.");
            energy[channel] += value;
        }
    }
    test::require(receivers > ids.size() / 4U, "The fixture must cover a meaningful receiver area.");
    return energy;
}

TEST(RendererScreenDiffuseGpu, AmbientVisibilityOnlyAttenuatesEnvironmentDiffuse) {
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(80, 60);
    auto world = corner();
    world.camera.position = {};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 4.F;
    world.camera.orthographic_height_m = 3.F;
    world.camera.far_distance_m = 30.F;
    world.environment.strength = 1.F;
    world.sections.pop_back();
    FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false};
    frame.ao_radius = 1.F;
    frame.ao_intensity = 3.F;
    auto const measure = [&](bool enabled, bool ray) {
        auto request = frame;
        request.ambient_occlusion = enabled;
        request.ray_ambient_occlusion = ray;
        auto const  energy = receiver_energy(viewer, world, request);
        auto const& plan = viewer.frame_plan();
        EXPECT_EQ(plan.executes(Stage::Occlusion), enabled);
        if (enabled) {
            EXPECT_EQ(plan.occlusion.effective, ray ? FrameProvider::RayTracedOcclusion : FrameProvider::ScreenSpaceOcclusion);
        }
        return energy;
    };
    test::publish(viewer, world, true);
    auto const plane = measure(false, false);
    ASSERT_GT(plane[0], 1.);
    for (bool ray : {false, true}) {
        EXPECT_EQ(measure(true, ray), plane) << "An isolated plane must not occlude itself";
    }

    // The box touches the wall. Only wall pixels enter the energy comparison.
    auto blocker = test::section(2);
    test::set_scale(blocker, {.8F, 1.F, .5F});
    test::set_translation(blocker, {0, 0, 2.7F});
    world.sections.push_back(blocker);
    test::publish(viewer, world, true);
    auto const open = measure(false, false);
    for (bool ray : {false, true}) {
        SCOPED_TRACE(ray);
        auto const contact = measure(true, ray);
        EXPECT_GT(contact[0], 0.);
        EXPECT_LT(contact[0], open[0] * .995);
        auto diagnostic = frame;
        diagnostic.output = Output::Occlusion;
        diagnostic.ray_ambient_occlusion = ray;
        diagnostic.diffuse_indirect_off = true;
        viewer.draw(world.camera, diagnostic);
        ASSERT_TRUE(viewer.frame_plan().executes(Stage::Occlusion));
        ASSERT_FALSE(viewer.frame_plan().executes(Stage::Lighting));
        auto const pixels = viewer.capture();
        auto const ids = viewer.capture_surface_ids().pixels;
        ASSERT_EQ(pixels.size(), ids.size() * 4U);
        unsigned dark = 0;
        for (std::size_t i = 0; i < ids.size(); ++i) {
            dark += ids[i] == scene::EntityId{1} && pixels[i * 4] < 245;
        }
        EXPECT_GT(dark, 20U) << "The standalone estimator must remain available when composable AO is disabled";
    }

    world.sections.front().material.metallic = 1.F;
    test::publish(viewer, world, true);
    auto const glossy = measure(false, false);
    ASSERT_GT(glossy[0], 1.);
    for (bool ray : {false, true}) {
        EXPECT_EQ(measure(true, ray), glossy) << "A metallic receiver has no reflected diffuse environment term";
    }

    // Separate red emission and green direct light on the same occluded pixels.
    world.environment.strength = 0.F;
    world.sections.front().material.metallic = 0.F;
    world.sections.front().material.emission = {.25F, 0, 0};
    world.lights = test::world().lights;
    auto& light = world.lights.front().properties;
    light.direction = {0, 0, -1};
    light.color = {0, 1, 0};
    light.intensity = 2.F;
    test::publish(viewer, world, true);
    auto const direct = measure(false, false);
    ASSERT_GT(direct[0], 1.);
    ASSERT_GT(direct[1], 1.);
    EXPECT_EQ(direct[2], 0.);
    for (bool ray : {false, true}) {
        EXPECT_EQ(measure(true, ray), direct);
    }
}

TEST(RendererScreenDiffuseGpu, AmbientVisibilityFollowsProviderAndPreservesRawReference) {
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(64, 48);
    auto world = corner();
    test::publish(viewer, world, true);
    FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false, .screen_space_diffuse = true};
    auto const   screen = receiver_energy(viewer, world, frame);
    ASSERT_GT(screen[0], 1.);
    for (bool ray : {false, true}) {
        frame.ambient_occlusion = true;
        frame.ray_ambient_occlusion = ray;
        EXPECT_EQ(receiver_energy(viewer, world, frame), screen);
        EXPECT_FALSE(viewer.frame_plan().executes(Stage::Occlusion));
    }

    world.environment.strength = 1.F;
    test::publish(viewer, world, true);
    frame.screen_space_diffuse = false;
    frame.ambient_occlusion = false;
    frame.diffuse_probes = true;
    frame.probe_updates_per_frame = 512;
    auto const probes = receiver_energy(viewer, world, frame);
    ASSERT_EQ(viewer.probes_pending(), 0U);
    ASSERT_EQ(viewer.frame_plan().diffuse.effective, FrameProvider::DiffuseProbes);
    ASSERT_GT(probes[0], 1.);
    for (bool ray : {false, true}) {
        SCOPED_TRACE(ray);
        frame.ambient_occlusion = true;
        frame.ray_ambient_occlusion = ray;
        EXPECT_EQ(receiver_energy(viewer, world, frame), probes);
        EXPECT_FALSE(viewer.frame_plan().executes(Stage::Occlusion));
        auto fallback = frame;
        fallback.probe_spacing = 0.F;
        auto const recovered = receiver_energy(viewer, world, fallback);
        EXPECT_EQ(viewer.frame_plan().diffuse.fallback, FrameFallback::InvalidProbeGrid);
        EXPECT_EQ(viewer.frame_plan().diffuse.effective, FrameProvider::EnvironmentDiffuse);
        EXPECT_TRUE(viewer.frame_plan().executes(Stage::Occlusion));
        fallback.diffuse_probes = false;
        EXPECT_EQ(receiver_energy(viewer, world, fallback), recovered);
        fallback.ambient_occlusion = false;
        EXPECT_GT(receiver_energy(viewer, world, fallback)[0], recovered[0]);
    }

    frame.output = Output::PathReference;
    frame.reference_bounces = 2;
    frame.reference_samples = 1;
    auto const reference = [&](bool enabled, bool ray) {
        frame.ambient_occlusion = enabled;
        frame.ray_ambient_occlusion = ray;
        viewer.camera_moved(); // Force fresh sample zero instead of reusing a saturated image.
        viewer.draw(world.camera, frame);
        EXPECT_TRUE(viewer.frame_plan().executes(Stage::Reference));
        EXPECT_FALSE(viewer.frame_plan().executes(Stage::Occlusion));
        return viewer.capture_linear(Output::PathReference);
    };
    auto const raw = reference(false, false);
    for (bool ray : {false, true}) {
        test::require_close_images(
            reference(true, ray), raw, 3, [](float, float) { return 0.F; }, "AO settings changed raw Path Reference radiance");
    }
}

TEST(RendererScreenDiffuseGpu, MovingEmitterAndOcclusion) {
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(64, 48);
    auto world = corner();
    world.camera.position = {};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 2.F;
    world.camera.orthographic_height_m = 1.5F;
    auto& receiver = world.sections[0];
    test::set_translation(receiver, {0, 0, 2.F});
    receiver.material.specular_factor = 0;
    auto& emitter = world.sections[1];
    DirectX::XMStoreFloat4x4(&emitter.transform, DirectX::XMMatrixIdentity());
    test::set_scale(emitter, {6, 6, .1F});
    test::set_translation(emitter, {0, 0, -2});

    FrameOptions screen{.technique = Technique::Off, .ambient_occlusion = false, .screen_space_diffuse = true};
    screen.ssil_radius = 6;
    FrameOptions probes{.technique = Technique::RayTraced, .ambient_occlusion = false, .diffuse_probes = true};
    probes.probe_spacing = 1;
    probes.probe_radius = 6;
    probes.probe_updates_per_frame = 64;
    auto const measure = [&](char const* state) {
        test::publish(viewer, world, true);
        auto const ssil = receiver_energy(viewer, world, screen);
        auto const first = receiver_energy(viewer, world, probes);
        auto       settled = first;
        unsigned   frames = 1;
        while (viewer.probes_pending() && frames < 12) {
            settled = receiver_energy(viewer, world, probes);
            ++frames;
        }
        EXPECT_EQ(viewer.probes_pending(), 0U);
        FrameOptions reference;
        reference.output = Output::PathReference;
        reference.reference_bounces = 2;
        reference.reference_samples = 32;
        reference.reference_samples_per_frame = 32;
        reference.mesh_light_sampling = true;
        viewer.draw(world.camera, reference);
        auto const            image = viewer.capture_linear(reference.output);
        std::array<double, 3> path{};
        for (std::size_t i = 0; i < image.pixels.size(); i += 4) {
            for (std::size_t c = 0; c < 3; ++c) {
                path[c] += image.pixels[i + c];
            }
        }
        constexpr double pixels = 64 * 48;
        std::cout << "Diffuse " << state << ", mean red, SSIL " << ssil[0] / pixels << ", first probe " << first[0] / pixels
                  << ", settled probe " << settled[0] / pixels << ", path " << path[0] / pixels << ", probe frames " << frames << ".\n";
        EXPECT_EQ(ssil[0], 0.) << "A source behind the camera cannot contribute to screen-space gathering";
        return std::pair{settled[0], path[0]};
    };
    auto const [lit, lit_path] = measure("behind camera");
    EXPECT_GT(lit, 1.);
    EXPECT_GT(lit_path, 1.);
    test::set_translation(emitter, {.3F, 0, -1.5F});
    emitter.material.emission.x = 1.F;
    auto const [moved, moved_path] = measure("moved and dimmed");
    EXPECT_LT(moved, lit);
    EXPECT_LT(moved_path, lit_path);
    auto blocker = test::section(3);
    test::set_scale(blocker, {12.F, 12.F, .1F});
    test::set_translation(blocker, {0, 0, -.5F});
    world.sections.push_back(blocker);
    auto const [blocked, blocked_path] = measure("blocked");
    EXPECT_EQ(blocked_path, 0.);
    EXPECT_LT(blocked, moved * .1);
}

TEST(RendererScreenDiffuseGpu, CurrentFrameBounce) {
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(96, 64);
    FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false, .screen_space_diffuse = true};
    for (auto primary :
         {scene::PrimaryVisibility::Raster, scene::PrimaryVisibility::VisibilityBuffer, scene::PrimaryVisibility::SoftwareRay}) {
        SCOPED_TRACE(static_cast<int>(primary));
        auto world = corner();
        frame.visibility_buffer = primary == scene::PrimaryVisibility::VisibilityBuffer;
        frame.software_primary = primary == scene::PrimaryVisibility::SoftwareRay;
        static_cast<void>(test::publish(viewer, world, frame.software_primary));
        auto const red = receiver_energy(viewer, world, frame);
        EXPECT_GT(red[0], 1.);
        EXPECT_EQ(red[1] + red[2], 0.);
        auto const repeated = receiver_energy(viewer, world, frame);
        EXPECT_EQ(repeated, red);
        world.sections.back().material.emission = {0, 0, 3};
        static_cast<void>(test::publish(viewer, world, frame.software_primary));
        auto const blue = receiver_energy(viewer, world, frame);
        EXPECT_EQ(blue[0] + blue[1], 0.);
        EXPECT_GT(blue[2], 1.);
    }

    frame.software_primary = false;
    frame.visibility_buffer = false;
    auto world = corner();
    static_cast<void>(test::publish(viewer, world, false));
    auto const red = receiver_energy(viewer, world, frame);
    frame.ssil_strength = 0.5F;
    EXPECT_DOUBLE_EQ(receiver_energy(viewer, world, frame)[0], red[0] * 0.5);
    frame.ssil_radius = 0.01F;
    EXPECT_EQ(receiver_energy(viewer, world, frame)[0], 0.);
    frame.ssil_radius = 3.F;
    frame.ssil_strength = 1.F;
    world.sections.front().material.metallic = 1.F;
    static_cast<void>(test::publish(viewer, world, false));
    EXPECT_EQ(receiver_energy(viewer, world, frame)[0], 0.);

    // A grazing light directly illuminates only the side panel. Its
    // diffuse lobe should transfer light, its specular lobe should not.
    world = corner();
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 4.5F;
    world.camera.orthographic_height_m = 3.F;
    world.lights = test::world().lights;
    world.lights.front().properties.direction = {-1, 0, 0};
    world.lights.front().properties.intensity = 10.F;
    world.sections.back().material.emission = {};
    world.sections.back().material.base_color = {0.8F, 0, 0};
    static_cast<void>(test::publish(viewer, world, false));
    auto const reflected = receiver_energy(viewer, world, frame);
    EXPECT_GT(reflected[0], 1.);
    EXPECT_EQ(reflected[1] + reflected[2], 0.);
    world.sections.back().material.metallic = 1.F;
    static_cast<void>(test::publish(viewer, world, false));
    EXPECT_EQ(receiver_energy(viewer, world, frame)[0], 0.);

    world = corner();
    world.environment.strength = 1.F;
    world.sections.back().material.emission = {};
    static_cast<void>(test::publish(viewer, world, false));
    frame.screen_space_diffuse = false;
    auto const unoccluded = receiver_energy(viewer, world, frame);
    frame.screen_space_diffuse = true;
    auto const occluded = receiver_energy(viewer, world, frame);
    EXPECT_LT(occluded[0], unoccluded[0]);
    EXPECT_GT(occluded[0], 0.);

    world.sections.back().material.emission = {3, 0, 0};
    test::set_translation(world.sections.back(), {12, 0, 2});
    viewer.resize(97, 63);
    static_cast<void>(test::publish(viewer, world, false));
    frame.screen_space_diffuse = false;
    auto const environment = receiver_energy(viewer, world, frame);
    EXPECT_GT(environment[0], 1.);
    frame.screen_space_diffuse = true;
    auto const offscreen = receiver_energy(viewer, world, frame);
    for (std::size_t channel = 0; channel < environment.size(); ++channel) {
        // Separate lighting variants may fuse operations differently.
        EXPECT_NEAR(offscreen[channel], environment[channel], 0.00002 * environment[channel]);
    }
}
} // namespace
