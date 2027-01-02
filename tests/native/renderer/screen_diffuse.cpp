#include "tests/support/primary_cases.h"
#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"

#include "engine/platform/pfm_image.h"

#include <array>
#include <cmath>
#include <iostream>
#include <memory>
#include <numbers>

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
        diagnostic.diffuse_indirect = scene::DiffuseIndirect::Off;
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

TEST(RendererScreenDiffuseGpu, AuthoredOcclusionFollowsTheShadedSurface) {
    graphics::Device   device(test::validation());
    Renderer           viewer(device, test::shader_assets());
    constexpr unsigned width = 65, height = 49;
    constexpr auto     center = ((height / 2U) * width + width / 2U) * 4U;
    viewer.resize(width, height);

    auto world = test::world();
    world.camera.position = {0, 0, -6};
    world.environment.strength = 1.F;
    auto& light = world.lights.front().properties;
    light.intensity = 1.F;
    light.color = {0, 1, 0};
    light.shadows = false;
    auto wall = test::section(1);
    test::set_scale(wall, {4, 3, .1F});
    wall.material.specular_factor = 0;
    wall.material.base_color = {1, 1, 0};
    wall.material.emission = {0, 0, .25F};
    auto occlusion = std::make_shared<assets::ImageAsset>();
    occlusion->encoded = platform::encode_pfm({.width = 1U, .height = 1U, .pixels = {0, 1, 1, 1}});
    wall.material.occlusion_texture.image = occlusion;
    wall.material.occlusion_texture.color_space = assets::TextureColorSpace::Linear;

    auto mirror = test::section(2);
    test::set_scale(mirror, {4, 3, .1F});
    mirror.material.metallic = 1;
    mirror.material.roughness = .06F;
    FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false};
    for (bool reflected : {false, true}) {
        SCOPED_TRACE(reflected);
        // Observe the same Lambertian wall first directly, then behind the
        // camera via the mirror. Both normals lie on the environment equator.
        test::set_translation(wall, {0, 0, reflected ? -8.F : 0.F});
        light.direction = {0, 0, reflected ? 1.F : -1.F};
        world.sections = {wall};
        if (reflected)
            world.sections.push_back(mirror);
        frame.output = reflected ? Output::Reflections : Output::Lighting;
        frame.specular_indirect = reflected ? scene::SpecularIndirect::RayTraced : scene::SpecularIndirect::Environment;
        for (float strength : {0.F, .5F, 1.F}) {
            SCOPED_TRACE(strength);
            world.sections.front().material.occlusion_strength = strength;
            static_cast<void>(test::publish(viewer, world, reflected));
            viewer.draw(world.camera, frame);
            auto const image = viewer.capture_linear(frame.output);
            // Raw reflected radiance precedes the mirror's own BSDF. The
            // occlusion map affects ambient, leaving direct and emission intact.
            if (reflected)
                EXPECT_NEAR(image.pixels[center + 3], 1.F, .0001F);
            EXPECT_NEAR(image.pixels[center], .185F * (1.F - strength), .001F);
            // One lux of pure green is 1 / 0.7152 in linear Rec.709 G.
            constexpr float direct_green = std::numbers::inv_pi_v<float> / .7152F;
            EXPECT_NEAR(image.pixels[center + 1], .205F * (1.F - strength) + direct_green, .001F);
            EXPECT_NEAR(image.pixels[center + 2], .25F, .001F);
        }
    }
}

TEST(RendererScreenDiffuseGpu, AmbientVisibilityFollowsProviderAndPreservesRawReference) {
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(64, 48);
    auto world = corner();
    test::publish(viewer, world, true);
    FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false, .diffuse_indirect = scene::DiffuseIndirect::ScreenSpace};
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
    frame.ambient_occlusion = false;
    frame.diffuse_indirect = scene::DiffuseIndirect::Probes;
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
        fallback.diffuse_indirect = scene::DiffuseIndirect::Environment;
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
        EXPECT_FALSE(viewer.frame_plan().executes(Stage::Probes));
        EXPECT_FALSE(viewer.frame_plan().executes(Stage::Reflections));
        EXPECT_FALSE(viewer.frame_plan().executes(Stage::Composition));
        return viewer.capture_linear(Output::PathReference);
    };
    auto const raw = reference(false, false);
    frame.diffuse_indirect = scene::DiffuseIndirect::Probes;
    frame.specular_indirect = scene::SpecularIndirect::RayTraced;
    frame.indirect_ray_budget = 48;
    for (bool ray : {false, true}) {
        test::require_close_images(
            reference(true, ray), raw, 3, [](float, float) { return 0.F; },
            "Interactive lighting settings changed raw Path Reference radiance");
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

    FrameOptions screen{.technique = Technique::Off, .ambient_occlusion = false, .diffuse_indirect = scene::DiffuseIndirect::ScreenSpace};
    screen.ssil_radius = 6;
    FrameOptions probes{.technique = Technique::RayTraced, .ambient_occlusion = false, .diffuse_indirect = scene::DiffuseIndirect::Probes};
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
        EXPECT_TRUE(viewer.frame_plan().uses_probes);
        EXPECT_FALSE(viewer.frame_plan().effective.uses_screen_diffuse());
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

TEST(RendererScreenDiffuseGpu, IndependentCoverage) {
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(80, 60);
    auto world = corner();
    world.camera.position = {};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 4.F;
    world.camera.orthographic_height_m = 3.F;
    world.camera.far_distance_m = 30.F;
    // Every first hit, including the receiver, emits unit radiance. With no
    // sky or direct light, a Lambert receiver can return at most its albedo
    // in the indirect term, irrespective of how much the screen resolves.
    for (unsigned axis = 0; axis < 3; ++axis) {
        for (auto sign : {-1.F, 1.F}) {
            auto wall = test::section(world.sections.size() + 1U);
            test::set_scale(wall, {axis == 0 ? .1F : 17.F, axis == 1 ? .1F : 17.F, axis == 2 ? .1F : 17.F});
            test::set_translation(wall, {axis == 0 ? sign * 8.F : 0.F, axis == 1 ? sign * 8.F : 0.F, axis == 2 ? sign * 8.F : 0.F});
            world.sections.push_back(wall);
        }
    }
    for (auto& section : world.sections) {
        section.material.emission = {1, 1, 1};
        section.material.specular_factor = 0;
    }
    FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false, .diffuse_indirect = scene::DiffuseIndirect::Probes};
    frame.probe_spacing = 1.F;
    frame.probe_radius = 30.F;
    frame.probe_updates_per_frame = 64;
    frame.indirect_debug = IndirectDebug::DiffuseWeights;
    test::publish(viewer, world, false);
    auto const fallback = receiver_energy(viewer, world, frame);
    EXPECT_EQ(viewer.frame_plan().diffuse.fallback, FrameFallback::RaySceneUnavailable);
    EXPECT_EQ(fallback[0], 0.);
    EXPECT_EQ(fallback[1], 0.);
    EXPECT_GT(fallback[2], 1.);

    test::publish(viewer, world, true);
    auto const partial = receiver_energy(viewer, world, frame);
    EXPECT_GT(partial[2], 1.) << "Unwritten probe cells must retain environment coverage";
    for (unsigned i = 0; viewer.probes_pending() && i < 12; ++i) {
        viewer.draw(world.camera, frame);
    }
    ASSERT_EQ(viewer.probes_pending(), 0U);
    auto const capture = [&](FrameOptions request, IndirectDebug debug) {
        request.indirect_debug = debug;
        viewer.draw(world.camera, request);
        EXPECT_EQ(viewer.frame_plan().effective.indirect_debug, debug);
        return viewer.capture_linear();
    };
    auto const weights = capture(frame, IndirectDebug::DiffuseWeights);
    auto const diffuse = capture(frame, IndirectDebug::DiffuseRadiance);
    auto const final = capture(frame, IndirectDebug::None);
    auto       control = frame;
    control.diffuse_indirect = scene::DiffuseIndirect::Environment;
    auto const environment = capture(control, IndirectDebug::DiffuseRadiance);
    control.diffuse_indirect = scene::DiffuseIndirect::ScreenSpace;
    auto const screen = capture(control, IndirectDebug::DiffuseRadiance);
    auto const screen_weights = capture(control, IndirectDebug::DiffuseWeights);
    auto const screen_final = capture(control, IndirectDebug::None);
    EXPECT_FALSE(viewer.frame_plan().uses_probes);
    EXPECT_FALSE(viewer.frame_plan().pass(Stage::Probes).required);
    auto const ids = viewer.capture_surface_ids().pixels;
    unsigned   overlap = 0;
    for (std::size_t pixel = 0; pixel < ids.size(); ++pixel) {
        if (ids[pixel] != scene::EntityId{1}) {
            continue;
        }
        auto const  i = 4U * pixel;
        float const s = screen_weights.pixels[i];
        EXPECT_EQ(screen_weights.pixels[i + 1], 0.F);
        EXPECT_EQ(weights.pixels[i], 0.F);
        EXPECT_NEAR(s + screen_weights.pixels[i + 2], 1.F, .00001F);
        EXPECT_NEAR(weights.pixels[i + 1] + weights.pixels[i + 2], 1.F, .00001F);
        EXPECT_NEAR(screen_final.pixels[i] - screen.pixels[i], 1.F, .002F);
        EXPECT_NEAR(environment.pixels[i], 0.F, .00001F);
        EXPECT_NEAR(screen.pixels[i], .8F * s, .001F);
        EXPECT_LE(diffuse.pixels[i], .801F);
        EXPECT_NEAR(final.pixels[i] - diffuse.pixels[i], 1.F, .002F) << "Receiver emission must be invariant";
        if (s > .01F && weights.pixels[i + 1] > .1F) {
            ++overlap;
        }
    }
    ASSERT_GT(overlap, 20U);
    world.camera.position.x = -1.85F;
    viewer.camera_moved();
    auto const moved = receiver_energy(viewer, world, control);
    EXPECT_NEAR(moved[0], 0., .001) << "The emitter has left the screen";
    EXPECT_GT(receiver_energy(viewer, world, frame)[1], 1.);

    auto const settle = [&] {
        for (unsigned i = 0; i < 12 && viewer.probes_pending(); ++i) {
            viewer.draw(world.camera, frame);
        }
        ASSERT_EQ(viewer.probes_pending(), 0U);
    };
    settle();
    auto const offscreen = capture(frame, IndirectDebug::DiffuseRadiance);
    auto const offscreen_control = capture(control, IndirectDebug::DiffuseRadiance);
    double     probe_energy = 0;
    auto const moved_ids = viewer.capture_surface_ids().pixels;
    for (std::size_t pixel = 0; pixel < moved_ids.size(); ++pixel) {
        if (moved_ids[pixel] == scene::EntityId{1}) {
            for (unsigned channel = 0; channel < 3; ++channel) {
                auto const offset = 4U * pixel + channel;
                ASSERT_NEAR(offscreen_control.pixels[offset], 0.F, .001F);
                probe_energy += offscreen.pixels[offset];
            }
        }
    }
    EXPECT_GT(probe_energy, 1.);
    world.camera.position.x = 0;
    viewer.camera_moved();
    EXPECT_GT(receiver_energy(viewer, world, control)[0], 1.);
    receiver_energy(viewer, world, frame);
    settle();
    test::require_close_images(
        capture(frame, IndirectDebug::DiffuseRadiance), diffuse, 3, [](float, float) { return .002F; }, "Settled emitter re-entry");
}

TEST(RendererScreenDiffuseGpu, CurrentFrameBounce) {
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(96, 64);
    FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false, .diffuse_indirect = scene::DiffuseIndirect::ScreenSpace};
    for (auto const& primary : tajs::test::primary_cases) {
        SCOPED_TRACE(primary.label);
        auto world = corner();
        primary.apply(frame);
        static_cast<void>(test::publish(viewer, world, frame.software_primary()));
        auto const red = receiver_energy(viewer, world, frame);
        EXPECT_GT(red[0], 1.);
        EXPECT_EQ(red[1] + red[2], 0.);
        auto const repeated = receiver_energy(viewer, world, frame);
        EXPECT_EQ(repeated, red);
        frame.surface_emission = false;
        EXPECT_EQ(receiver_energy(viewer, world, frame), red);
        frame.surface_emission = true;
        world.sections.back().material.emission = {0, 0, 3};
        static_cast<void>(test::publish(viewer, world, frame.software_primary()));
        auto const blue = receiver_energy(viewer, world, frame);
        EXPECT_EQ(blue[0] + blue[1], 0.);
        EXPECT_GT(blue[2], 1.);
    }

    tajs::test::visibility_buffer.apply(frame);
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
    for (auto primary : test::primary_cases) {
        auto source = frame;
        primary.apply(source);
        source.transmission = false;
        test::publish(viewer, world, source.software_primary());
        auto const control = receiver_energy(viewer, world, source);
        EXPECT_GT(control[0], 1.);
        for (bool specular : {true, false}) {
            source.direct_diffuse = false;
            source.direct_specular = specular;
            auto const hidden = receiver_energy(viewer, world, source);
            std::cout << std::format("Screen diffuse {} specular={} red={} hidden={}\n", primary.label, specular, control[0], hidden[0]);
            EXPECT_NEAR(hidden[0], control[0], .002 * control[0] + 1e-6);
            EXPECT_EQ(hidden[1] + hidden[2], 0.);
        }
        // A camera-hidden wall still needs its own visibility. The shutter
        // is left of the orthographic frustum and intercepts all -X rays.
        auto blocked = world;
        blocked.lights.front().properties.shadows = true;
        auto& shutter = blocked.sections.emplace_back(test::section(3));
        test::set_scale(shutter, {.1F, 5, 4});
        test::set_translation(shutter, {-3.5F, 0, 2});
        test::publish(viewer, blocked, true);
        source.technique = Technique::RayTraced;
        EXPECT_EQ(receiver_energy(viewer, blocked, source)[0], 0.);
        EXPECT_EQ(viewer.frame_plan().visibility.effective, FrameProvider::RayTracedShadows);
        source.technique = Technique::Off;
        EXPECT_NEAR(receiver_energy(viewer, blocked, source)[0], control[0], .002 * control[0] + 1e-6);
        EXPECT_FALSE(viewer.frame_plan().pass(Stage::Visibility).required);
        auto dark = world;
        dark.lights.front().properties.intensity = 0;
        test::publish(viewer, dark, source.software_primary());
        EXPECT_EQ(receiver_energy(viewer, dark, source)[0], 0.);
    }
    world.sections.back().material.metallic = 1.F;
    static_cast<void>(test::publish(viewer, world, false));
    EXPECT_EQ(receiver_energy(viewer, world, frame)[0], 0.);

    world = corner();
    world.environment.strength = 1.F;
    world.sections.back().material.emission = {};
    static_cast<void>(test::publish(viewer, world, false));
    frame.diffuse_indirect = scene::DiffuseIndirect::Environment;
    auto const unoccluded = receiver_energy(viewer, world, frame);
    frame.diffuse_indirect = scene::DiffuseIndirect::ScreenSpace;
    auto const occluded = receiver_energy(viewer, world, frame);
    EXPECT_LT(occluded[0], unoccluded[0]);
    EXPECT_GT(occluded[0], 0.);

    world.sections.back().material.emission = {3, 0, 0};
    test::set_translation(world.sections.back(), {12, 0, 2});
    viewer.resize(97, 63);
    static_cast<void>(test::publish(viewer, world, false));
    frame.diffuse_indirect = scene::DiffuseIndirect::Environment;
    auto const environment = receiver_energy(viewer, world, frame);
    EXPECT_GT(environment[0], 1.);
    frame.diffuse_indirect = scene::DiffuseIndirect::ScreenSpace;
    auto const offscreen = receiver_energy(viewer, world, frame);
    for (std::size_t channel = 0; channel < environment.size(); ++channel) {
        // Separate lighting variants may fuse operations differently.
        EXPECT_NEAR(offscreen[channel], environment[channel], 0.00002 * environment[channel]);
    }
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;
    frame.specular_indirect = scene::SpecularIndirect::Off;
    EXPECT_EQ(receiver_energy(viewer, world, frame), (std::array<double, 3>{}));
    EXPECT_FALSE(viewer.frame_plan().effective.uses_screen_diffuse());
}
} // namespace
