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

TEST(RendererScreenDiffuseGpu, MovingEmitterAndOcclusion) {
    graphics::Device device(test::use_warp(), test::validation());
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
    graphics::Device device(test::use_warp(), test::validation());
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
