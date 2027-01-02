#include "tests/support/primary_cases.h"
#include "tests/support/graphics.h"
#include "tests/support/path_inspection.h"
#include "tests/support/render_fixture.h"

#include "engine/platform/pfm_image.h"

#include <array>
#include <memory>
#include <numbers>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace tajs;
constexpr unsigned        width = 65;
constexpr unsigned        height = 49;
constexpr std::size_t     center = (height / 2U) * width + width / 2U;
constexpr scene::EntityId durable_id = 0x1234'5678'9ABCULL;

using tajs::test::require;

void require_color(renderer::Renderer& renderer) {
    auto const       image = renderer.capture_linear();
    std::array const expected{0.2F, 0.4F, 0.7F};
    for (unsigned channel = 0; channel < 3; ++channel) {
        auto const actual = image.pixels[center * 4U + channel];
        require(std::isfinite(actual) && std::abs(actual - expected[channel]) < 0.0002F,
                "Primary visibility and transport modes must preserve an unlit material's linear radiance.");
    }
}

void verify_modes(renderer::Renderer& renderer) {
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    auto object = test::section(durable_id);
    object.material.unlit = true;
    object.material.base_color = {0.2F, 0.4F, 0.7F};
    // Toggling unlit must bypass optical values retained from a lit material in
    // raster, software primary, and both path estimators.
    object.material.transmission = 1;
    object.material.index_of_refraction = 1.52F;
    object.material.thickness_m = 0.7F;
    object.material.attenuation_distance_m = 0.4F;
    object.material.attenuation_color = {0.1F, 0.3F, 0.6F};
    object.material.dispersion = 0.25F;
    test::set_scale(object, {-3, 3, 0.2F});
    world.sections.push_back(object);
    static_cast<void>(test::publish(renderer, world, true));
    renderer::FrameOptions frame;
    frame.ambient_occlusion = false;
    renderer.draw(world.camera, frame);
    require_color(renderer);
    require(renderer.capture_surface_ids().pixels[center] == durable_id, "Raster picking must retain all 64 durable identity bits.");
    frame.output = renderer::Output::BaseColor;
    renderer.draw(world.camera, frame);
    auto const raster_material = renderer.capture();

    frame.primary_visibility = tajs::scene::PrimaryVisibility::SoftwareRay;
    renderer.draw(world.camera, frame);
    auto const software_material = renderer.capture();
    for (unsigned channel = 0; channel < 3; ++channel) {
        require(raster_material[center * 4U + channel] == software_material[center * 4U + channel],
                "Raster and software shared surfaces must expose the same material diagnostic.");
    }
    require(renderer.capture_surface_ids().pixels[center] == durable_id,
            "Software first-hit visibility must resolve durable IDs through its current source row.");
    frame.output = renderer::Output::Lighting;
    renderer.draw(world.camera, frame);
    require_color(renderer);
    require(renderer.frame_plan().primary.effective == renderer::FrameProvider::SoftwarePrimary &&
                !renderer.frame_plan().executes(renderer::Stage::Culling),
            "Requested software primary visibility must execute its real provider.");

    test::set_translation(world.sections.front(), {0.25F, 0, 0});
    static_cast<void>(test::publish(renderer, world, true));
    frame.output = renderer::Output::MotionVectors;
    renderer.draw(world.camera, frame);
    auto const motion = renderer.capture_linear(renderer::Output::MotionVectors);
    require(std::abs(motion.pixels[center * 4U]) > 0.001F && motion.pixels[center * 4U + 3U] > 0.5F,
            "Software primary motion must use the prior transform of the same durable surface.");

    frame.output = renderer::Output::Lighting;
    frame.primary_visibility = tajs::scene::PrimaryVisibility::Raster;
    frame.path_transport = true;
    frame.surface_emission = false; // Unlit base color remains visible for either first-hit provider.
    frame.reference_bounces = 1;
    frame.reference_samples = 2;
    renderer.draw(world.camera, frame);
    require_color(renderer);
    require(renderer.path_samples() == 1 && renderer.frame_plan().path_uses_surface() &&
                renderer.frame_plan().output_producer.effective == renderer::FrameProvider::PathIntegration &&
                !renderer.frame_plan().executes(renderer::Stage::Lighting),
            "Raster-assisted path mode must start transport from the shared raster interaction.");
    renderer.draw(world.camera, frame);
    require(renderer.path_samples() == 2, "Jittering raster primary visibility must not reset path accumulation.");
    require_color(renderer);

    frame.primary_visibility = tajs::scene::PrimaryVisibility::SoftwareRay;
    renderer.draw(world.camera, frame);
    require(renderer.path_samples() == 1 && !renderer.frame_plan().path_uses_surface(),
            "Changing the primary path estimator must start a fresh accumulation history.");
    require_color(renderer);
    frame.reference_denoise = true;
    renderer.draw(world.camera, frame);
    require(renderer.frame_plan().executes(renderer::Stage::Surface) && renderer.frame_plan().effective.software_primary() &&
                renderer.frame_plan().executes(renderer::Stage::Denoise),
            "Software path reconstruction must publish physical first-hit guides before filtering.");

    // Invalidating only the ray publication must preserve a declared, usable raster fallback.
    test::set_translation(world.sections.front(), {0, 0, 0});
    static_cast<void>(test::publish(renderer, world, false));
    frame.path_transport = false;
    frame.reference_denoise = false;
    {
        renderer.draw(world.camera, frame);
        require_color(renderer);
        auto const& plan = renderer.frame_plan();
        require(plan.requested.software_primary() && !plan.effective.software_primary() && test::visibility_buffer.matches(plan) &&
                    plan.primary.fallback == renderer::FrameFallback::RaySceneUnavailable,
                "Missing ray data must select hardware rasterization with visibility-buffer shading.");
    }

    // A back-facing, single-sided unlit sheet must not become an optical-volume
    // boundary merely because its retained thickness and transmission are positive.
    auto sheet_mesh = std::make_shared<assets::MeshAsset>();
    sheet_mesh->vertices = {
        {.position = {-4, -4, 0}, .normal = {0, 0, 1}},
        {.position = {4, -4, 0}, .normal = {0, 0, 1}},
        {.position = {0, 4, 0}, .normal = {0, 0, 1}},
    };
    sheet_mesh->indices = {0, 1, 2};
    sheet_mesh->min = {-4, -4, 0};
    sheet_mesh->max = {4, 4, 0};
    auto sheet = test::section(durable_id + 1);
    sheet.mesh = sheet_mesh;
    sheet.authored_outward_normals = false;
    sheet.material = object.material;
    sheet.material.base_color = {0.9F, 0.1F, 0.05F};
    sheet.material.double_sided = false;
    sheet.casts_shadows = false;
    test::set_translation(sheet, {0, 0, -1});
    world.sections.push_back(sheet);
    static_cast<void>(test::publish(renderer, world, true));
    frame = {};
    frame.ambient_occlusion = false;
    for (auto const& primary : test::primary_cases) {
        SCOPED_TRACE(primary.label);
        primary.apply(frame);
        renderer.draw(world.camera, frame);
        require_color(renderer);
        EXPECT_TRUE(primary.matches(renderer.frame_plan()));
        require(renderer.capture_surface_ids().pixels[center] == durable_id,
                "Primary visibility must reject a single-sided unlit back face despite stale optical settings.");
    }
}

void verify_interactions(renderer::Renderer& viewer) {
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    world.environment.strength = 0;
    auto mesh = std::make_shared<assets::MeshAsset>();
    mesh->vertices = {
        {.position = {-4, -4, 0}, .normal = {}, .uv = {0, 0}},
        {.position = {4, -4, 0}, .normal = {}, .uv = {1, 0}},
        {.position = {0, 4, 0}, .normal = {}, .uv = {.5F, 1}},
    };
    mesh->indices = {0, 1, 2};
    mesh->min = {-4, -4, 0};
    mesh->max = {4, 4, 0};
    auto& sheet = world.sections.emplace_back(test::section(durable_id));
    sheet.mesh = mesh;
    sheet.authored_outward_normals = false;
    sheet.casts_shadows = false;
    sheet.material.double_sided = true;
    sheet.material.base_color = {.5F, .3F, .2F};
    sheet.material.roughness = .55F;

    using Rgb = std::array<float, 3>;
    auto check = [&](renderer::Output output, Rgb expected) {
        static_cast<void>(test::publish(viewer, world, true));
        for (auto const& provider : tajs::test::primary_cases) {
            SCOPED_TRACE(provider.label);
            renderer::FrameOptions frame;
            frame.ambient_occlusion = false;
            frame.technique = renderer::Technique::Off;
            provider.apply(frame);
            frame.output = output;
            viewer.draw(world.camera, frame);
            EXPECT_TRUE(provider.matches(viewer.frame_plan()));
            EXPECT_EQ(viewer.capture_surface_ids().pixels[center], durable_id);
            auto const actual = viewer.capture_linear(output);
            for (unsigned channel = 0; channel < 3; ++channel)
                EXPECT_NEAR(actual.pixels[center * 4U + channel], expected[channel], output == renderer::Output::Normals ? .002F : .0005F);
        }
    };

    // The camera sees the back of a two-sided sheet. Missing normals use the
    // plane. A partially populated stream still has a valid interpolant.
    check(renderer::Output::Normals, {0, 0, -1});
    mesh = std::make_shared<assets::MeshAsset>(*mesh);
    mesh->vertices[1].normal = mesh->vertices[2].normal = {.6F, 0, .8F};
    sheet.mesh = mesh;
    check(renderer::Output::Normals, {-.6F, 0, -.8F});

    // A light behind the plane but in front of the shading normal cannot
    // contribute a reflected lobe, even when transmission enables both sides.
    auto& light = world.lights.front();
    light.properties.color = {1, 1, 1};
    light.properties.intensity = 1;
    light.properties.shadows = false;
    light.properties.direction = {-1, 0, .2F};
    sheet.material.diffuse_transmission = .5F;
    check(renderer::Output::Lighting, {0, 0, 0});
    sheet.material.diffuse_transmission = 0;

    auto normal = std::make_shared<assets::ImageAsset>();
    normal->encoded = platform::encode_pfm({.width = 1U, .height = 1U, .pixels = {.5F, .5F, 0.F, 1.F}});
    sheet.material.normal_texture.image = normal;
    sheet.material.normal_texture.color_space = assets::TextureColorSpace::Linear;
    check(renderer::Output::Normals, {0, 0, -1});

    // A 4 cd source at 2 m and a 1 lux directional source deliver the
    // same normal incidence. Doubling distance quarters the response.
    sheet.material.specular_factor = 0;
    light.properties.direction = {0, 0, -1};
    constexpr float inv_pi = std::numbers::inv_pi_v<float>;
    Rgb             expected{.5F * inv_pi, .3F * inv_pi, .2F * inv_pi};
    check(renderer::Output::Lighting, expected);
    light.properties.direction = {0, .6F, -.8F};
    check(renderer::Output::Lighting, {.8F * expected[0], .8F * expected[1], .8F * expected[2]});
    light.kind = scene::LightKind::Point;
    light.properties.range = 0;
    light.properties.intensity = 4;
    light.position = {0, 0, -2};
    check(renderer::Output::Lighting, expected);
    light.position.z = -4;
    for (auto& value : expected)
        value *= .25F;
    check(renderer::Output::Lighting, expected);
    light.properties.range = 3.F;
    check(renderer::Output::Lighting, {0, 0, 0});

    // Two attenuation lengths at normal incidence square each channel.
    // Black absorbs fully and a transparent channel remains unchanged.
    light.kind = scene::LightKind::Directional;
    light.properties.direction = {0, 0, 1};
    light.properties.intensity = 1;
    sheet.material.diffuse_transmission = 1;
    sheet.material.thickness_m = .2F;
    sheet.material.attenuation_distance_m = .1F;
    sheet.material.attenuation_color = {0, .5F, 1};
    check(renderer::Output::Lighting, {0, .25F * inv_pi, inv_pi});

    // Transmitted direct light has a separate owner even with both reflected
    // lobes disabled. Its material absorption survives turning off media.
    static_cast<void>(test::publish(viewer, world, true));
    renderer::FrameOptions controls;
    controls.technique = renderer::Technique::Off;
    controls.direct_diffuse = controls.direct_specular = controls.participating_media = false;
    controls.diffuse_indirect = scene::DiffuseIndirect::Off;
    controls.specular_indirect = scene::SpecularIndirect::Off;
    viewer.draw(world.camera, controls);
    EXPECT_NEAR(viewer.capture_linear().pixels[center * 4U + 2U], inv_pi, .0005F);
    controls.transmission = false;
    viewer.draw(world.camera, controls);
    EXPECT_EQ(viewer.capture_linear().pixels[center * 4U + 2U], 0.F);

    // Supplied tangent points along Y, while the UV derivative points along X.
    // One missing vertex must not discard the entire interpolated tangent.
    mesh = std::make_shared<assets::MeshAsset>(*mesh);
    for (auto& vertex : mesh->vertices)
        vertex.normal = {0, 0, 1};
    mesh->vertices[1].tangent = mesh->vertices[2].tangent = {0, 1, 0, 1};
    sheet.mesh = mesh;
    normal = std::make_shared<assets::ImageAsset>();
    normal->encoded = platform::encode_pfm({.width = 1U, .height = 1U, .pixels = {.8F, .5F, .9F, 1.F}});
    sheet.material.normal_texture.image = normal;
    check(renderer::Output::Normals, {0, .6F, -.8F});

    sheet.material.normal_texture = {};
    sheet.material.diffuse_transmission = 0;
    sheet.material.thickness_m = 0;
    sheet.material.specular_factor = 1;
    sheet.material.emission = {.25F, .125F, .0625F};
    world.environment.strength = 1;
    light.properties.direction = {0, 0, -1};
    static_cast<void>(test::publish(viewer, world, true));
    for (auto const& primary : tajs::test::primary_cases) {
        SCOPED_TRACE(primary.label);
        auto frame = controls;
        frame.ambient_occlusion = false;
        primary.apply(frame);
        auto sample = [&] {
            viewer.draw(world.camera, frame);
            auto const image = viewer.capture_linear();
            EXPECT_TRUE(primary.matches(viewer.frame_plan()));
            return std::array{image.pixels[center * 4U], image.pixels[0]};
        };
        auto const emission = sample();
        EXPECT_NEAR(emission[0], .25F, .0001F);
        EXPECT_GT(emission[1], 0.F);
        frame.surface_emission = false;
        frame.direct_diffuse = true;
        auto const diffuse = sample()[0];
        frame.direct_diffuse = false;
        frame.direct_specular = true;
        auto const specular = sample()[0];
        frame.direct_specular = false;
        frame.diffuse_indirect = scene::DiffuseIndirect::Environment;
        auto const indirect_diffuse = sample()[0];
        frame.diffuse_indirect = scene::DiffuseIndirect::Off;
        frame.specular_indirect = scene::SpecularIndirect::Environment;
        auto const indirect_specular = sample()[0];
        for (auto energy : {diffuse, specular, indirect_diffuse, indirect_specular})
            EXPECT_GT(energy, 0.F);
        frame.surface_emission = frame.direct_diffuse = frame.direct_specular = true;
        frame.diffuse_indirect = scene::DiffuseIndirect::Environment;
        auto const total = emission[0] + diffuse + specular + indirect_diffuse + indirect_specular;
        EXPECT_NEAR(sample()[0], total, .0005F);
        frame.environment_lighting = false;
        auto const background = sample();
        EXPECT_EQ(background[1], emission[1]);
        EXPECT_NEAR(background[0], emission[0] + diffuse + specular, .0005F);
        frame.visible_background = false;
        frame.environment_lighting = true;
        auto const illumination = sample();
        EXPECT_EQ(illumination[1], 0.F);
        EXPECT_NEAR(illumination[0], total, .0005F);
    }
}
} // namespace

TEST(RendererPrimaryModesGpu, Contracts) {
    auto               validation = tajs::test::validation();
    graphics::Device   device(validation);
    renderer::Renderer renderer(device, tajs::test::shader_assets());
    renderer.resize(width, height);
    verify_modes(renderer);
    verify_interactions(renderer);
    device.wait_idle();
}

TEST(RendererPrimaryModesGpu, TexturedConductorAndOccludedLambertian) {
    graphics::Device   device(test::validation());
    renderer::Renderer viewer(device, test::shader_assets());
    viewer.resize(width, height);
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    world.camera.far_distance_m = 15;
    world.environment.strength = 0;
    auto& light = world.lights.front().properties;
    light.direction = {0, 0, -1};
    light.color = {1, 1, 1};
    light.intensity = 1;
    light.shadows = true;
    auto& receiver = world.sections.emplace_back(test::section(durable_id));
    receiver.casts_shadows = false;
    test::set_scale(receiver, {3, 3, 1});
    test::set_translation(receiver, {.2F, 0, 0});
    auto texture = std::make_shared<assets::ImageAsset>();
    texture->encoded = platform::encode_pfm({.width = 1U, .height = 1U, .pixels = {1.F, .5F, .25F, 1.F}});
    receiver.material.base_color_texture.image = texture;
    receiver.material.base_color_texture.color_space = assets::TextureColorSpace::Linear;
    receiver.material.base_color = {.5F, .5F, .5F};
    constexpr std::array albedo{.5F, .25F, .125F};

    auto check = [&](renderer::Technique technique, float response) {
        SCOPED_TRACE(static_cast<int>(technique));
        static_cast<void>(test::publish(viewer, world, true));
        for (auto const& provider : test::primary_cases) {
            SCOPED_TRACE(provider.label);
            renderer::FrameOptions frame;
            provider.apply(frame);
            frame.ambient_occlusion = frame.environment_lighting = false;
            frame.diffuse_indirect = scene::DiffuseIndirect::Off;
            frame.specular_indirect = scene::SpecularIndirect::Off;
            frame.technique = technique;
            viewer.draw(world.camera, frame);
            auto const& plan = viewer.frame_plan();
            EXPECT_TRUE(provider.matches(plan));
            if (technique == renderer::Technique::Hard)
                EXPECT_EQ(plan.visibility.effective, renderer::FrameProvider::HardShadows);
            if (technique == renderer::Technique::RayTraced)
                EXPECT_EQ(plan.visibility.effective, renderer::FrameProvider::RayTracedShadows);
            EXPECT_EQ(viewer.capture_surface_ids().pixels[center], durable_id);
            auto const image = viewer.capture_linear();
            for (unsigned c = 0; c < albedo.size(); ++c)
                EXPECT_NEAR(image.pixels[center * 4U + c], response * albedo[c], .0005F) << "channel " << c;
        }
    };

    // At normal incidence a pure GGX conductor has G = 1, F = albedo
    // and D = 1 / (pi * roughness^4). Halving roughness multiplies
    // peak radiance by 16. There is no diffuse pedestal.
    constexpr float inv_pi = std::numbers::inv_pi_v<float>;
    receiver.material.metallic = 1;
    receiver.material.roughness = 1;
    check(renderer::Technique::Off, .25F * inv_pi);
    receiver.material.roughness = .5F;
    check(renderer::Technique::Off, 4.F * inv_pi);

    // The center ray hits (0, 0, -.5). A blocker two metres toward the
    // light leaves the camera ray clear. Unshadowed irradiance is .8 lux.
    receiver.material.metallic = receiver.material.specular_factor = 0;
    light.direction = {.6F, 0, -.8F};
    auto& blocker = world.sections.emplace_back(test::section(durable_id + 1));
    blocker.casts_shadows = true;
    test::set_translation(blocker, {1.2F, 0, -2.1F});
    check(renderer::Technique::Off, .8F * inv_pi);
    check(renderer::Technique::Hard, 0);
    check(renderer::Technique::RayTraced, 0);
    blocker.casts_shadows = false;
    check(renderer::Technique::Hard, .8F * inv_pi);
    check(renderer::Technique::RayTraced, .8F * inv_pi);
    device.wait_idle();
}

TEST(RendererPrimaryModesGpu, PublicationUsesEvaluatedReceiversAndCaptureUnion) {
    graphics::Device   device(test::validation());
    renderer::Renderer viewer(device, test::shader_assets());
    viewer.resize(width, height);
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    world.lights.front().properties.direction = {0, 1, 0};
    auto& receiver = world.sections.emplace_back(test::section(durable_id));
    world.bounds = receiver.bounds = test::bounds(receiver);
    renderer::FrameOptions frame;
    frame.technique = renderer::Technique::RayTraced;
    frame.direct_diffuse = frame.direct_specular = false;
    frame.transmission = true;
    auto const idle = viewer.set_interactive_world(world, frame);
    EXPECT_FALSE(idle.ray_tlas_rebuilt);
    EXPECT_FALSE(idle.ray_blas_uploaded);
    viewer.draw(world.camera, frame);
    EXPECT_EQ(viewer.frame_plan().availability.ray_scene, renderer::RaySceneStatus::Unavailable);
    EXPECT_FALSE(viewer.frame_plan().pass(renderer::Stage::Visibility).required);

    receiver.material.diffuse_transmission = .5F;
    viewer.set_interactive_world(world, frame);
    viewer.draw(world.camera, frame);
    EXPECT_EQ(viewer.frame_plan().visibility.effective, renderer::FrameProvider::RayTracedShadows);
    receiver.material.diffuse_transmission = 0;
    auto reference = frame;
    reference.output = renderer::Output::PathReference;
    std::array const batch{frame, reference};
    viewer.set_capture_world(world, batch);
    viewer.draw(world.camera, frame);
    EXPECT_EQ(viewer.frame_plan().availability.ray_scene, renderer::RaySceneStatus::Populated);
    EXPECT_FALSE(viewer.frame_plan().pass(renderer::Stage::Visibility).required);
    frame.primary_visibility = scene::PrimaryVisibility::SoftwareRay;
    viewer.set_capture_world(world, {&frame, 1}, false);
    viewer.draw(world.camera, frame);
    EXPECT_EQ(viewer.frame_plan().primary.fallback, renderer::FrameFallback::RaySceneUnavailable);
    EXPECT_EQ(viewer.frame_plan().primary.effective, renderer::FrameProvider::HardwareRaster);
    EXPECT_EQ(viewer.frame_plan().availability.ray_scene, renderer::RaySceneStatus::Unavailable);
    device.wait_idle();
}

TEST(RendererPrimaryModesGpu, CameraSwitchesPreserveReflectedSources) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    view.resize(width, height);
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = width / 8.F;
    world.camera.orthographic_height_m = height / 8.F;
    world.environment.strength = 0;
    auto& lamp = world.lights.front().properties;
    lamp.direction = {0, -1, 0};
    lamp.intensity = std::numbers::pi_v<float>;
    lamp.color = {1, 0, 0};
    lamp.shadows = false;
    // Orthographic +Z reflects up from z=y toward y+z=2. The same
    // wall is directly visible two metres above the center. Only the
    // wall faces the red lamp. Green comes exclusively from emission.
    auto floor = test::section(1, assets::PrimitiveKind::Plane);
    floor.transform = {6, 0, 0, 0, 0, .70710678F, -.70710678F, 0, 0, 1.8F, 1.8F, 0, 0, 0, 0, 1};
    floor.material.metallic = 1;
    floor.material.base_color = {1, 1, 1};
    floor.material.roughness = .05F;
    world.sections.push_back(floor);
    auto& wall = world.sections.emplace_back(test::section(2, assets::PrimitiveKind::Plane));
    wall.transform = {6, 0, 0, 0, 0, -.70710678F, -.70710678F, 0, 0, 1.8F, -1.8F, 0, 0, 2, 0, 1};
    wall.material.base_color = {.75F, 0, 0};
    wall.material.roughness = 1;
    wall.material.specular_factor = 0;
    constexpr auto visible = center - 16 * width;
    for (unsigned sources : {3U, 2U, 1U, 0U}) {
        lamp.intensity = (sources & 1) ? std::numbers::pi_v<float> : 0.F;
        wall.material.emission = {0, (sources & 2) ? .5F : 0.F, 0};
        test::publish(view, world, true);
        for (auto primary : test::primary_cases) {
            for (auto [path, wave] : {std::pair{false, false}, {true, true}, {true, false}}) {
                FrameOptions frame{
                    .technique = Technique::Off, .ambient_occlusion = false, .specular_indirect = scene::SpecularIndirect::RayTraced};
                primary.apply(frame);
                frame.path_transport = path;
                frame.path_wavefront = wave;
                frame.reference_samples = 1;
                frame.reference_bounces = 2;
                frame.diffuse_indirect = scene::DiffuseIndirect::Off;
                frame.environment_lighting = frame.visible_background = frame.transmission = frame.participating_media = false;
                if (path)
                    frame.path_pixel = std::array{width / 2, height / 2};
                std::array<float, 2> reflected{};
                for (unsigned switches : {3U, 1U, 2U, 0U}) {
                    SCOPED_TRACE(std::format("{} path={} wave={} sources={} camera={}", primary.label, path, wave, sources, switches));
                    frame.direct_diffuse = frame.direct_specular = switches & 1;
                    frame.surface_emission = switches & 2;
                    view.reset_surface_history();
                    view.draw(world.camera, frame);
                    auto const& plan = view.frame_plan();
                    ASSERT_TRUE(primary.matches(plan) && plan.available());
                    ASSERT_EQ(plan.integrates_paths(), path);
                    if (path) {
                        ASSERT_EQ(view.latest_completed_frame()->plan.effective.path_wavefront, wave);
                        ASSERT_EQ(view.latest_completed_frame()->path_samples_generated, 1U);
                    } else {
                        ASSERT_EQ(plan.specular.effective, FrameProvider::RayTracedReflections);
                        ASSERT_TRUE(plan.executes(Stage::Reflections));
                    }
                    auto const image = view.capture_linear();
                    if (path)
                        test::check_path_sample(*view.latest_completed_frame(), image, TransportTerm::IndirectSpecular);
                    for (unsigned c = 0; c < 2; ++c) {
                        unsigned const bit = 1U << c;
                        double const   direct = image.pixels.at(4 * visible + c);
                        double const   bounce = image.pixels.at(4 * center + c);
                        if ((sources & switches) & bit)
                            EXPECT_GT(direct, .35);
                        else
                            EXPECT_EQ(direct, 0.);
                        if (switches == 3) {
                            reflected[c] = static_cast<float>(bounce);
                            if (sources & bit)
                                EXPECT_GT(bounce, .35);
                            else
                                EXPECT_EQ(bounce, 0.);
                        }
                        EXPECT_NEAR(bounce, reflected[c], reflected[c] == 0 ? 0 : .002 * reflected[c] + 1e-6);
                    }
                    if (sources == 3)
                        std::cout << std::format("Wall {} path={} wave={} camera={} visible={},{} reflected={},{}\n", primary.label, path,
                                                 wave, switches, image.pixels[4 * visible], image.pixels[4 * visible + 1],
                                                 image.pixels[4 * center], image.pixels[4 * center + 1]);
                }
            }
        }
    }

    // The reflector itself lies between the wall and the lamp along -Y.
    // The primary has no direct-light work, so no camera map can supply this shadow.
    lamp.intensity = std::numbers::pi_v<float>;
    lamp.shadows = true;
    wall.material.emission = {0, .5F, 0};
    test::publish(view, world, true);
    for (auto primary : test::primary_cases) {
        FrameOptions frame{
            .technique = Technique::Hard, .ambient_occlusion = false, .specular_indirect = scene::SpecularIndirect::RayTraced};
        primary.apply(frame);
        frame.direct_diffuse = frame.direct_specular = frame.transmission = frame.surface_emission = false;
        frame.diffuse_indirect = scene::DiffuseIndirect::Off;
        for (auto shadows : {Technique::Off, Technique::Hard, Technique::Off}) {
            frame.technique = shadows;
            view.draw(world.camera, frame);
            ASSERT_FALSE(view.frame_plan().analytic_lighting_enabled());
            ASSERT_EQ(view.frame_plan().effective.technique, Technique::Off);
            auto const image = view.capture_linear();
            if (shadows == Technique::Off)
                EXPECT_GT(image.pixels.at(4 * center), .35F);
            else
                EXPECT_EQ(image.pixels.at(4 * center), 0.F);
            EXPECT_NEAR(image.pixels.at(4 * center + 1), .5F, .001F);
        }
    }
}
