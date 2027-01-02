#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace tajs;

using tajs::test::require;

constexpr unsigned width = 99;
constexpr unsigned height = 67;

void verify_specular_ownership(renderer::Renderer& viewer, scene::RenderWorldSnapshot world, float reference_red) {
    using namespace renderer;
    constexpr auto center = ((height / 2) * width + width / 2) * 4U;
    FrameOptions   frame;
    frame.ambient_occlusion = false;
    frame.specular_indirect = scene::SpecularIndirect::RayTraced;

    auto const capture = [&](FrameOptions request, IndirectDebug debug) {
        request.indirect_debug = debug;
        viewer.draw(world.camera, request);
        EXPECT_EQ(viewer.frame_plan().effective.indirect_debug, debug);
        auto const linear = viewer.capture_linear();
        return std::array{linear.pixels[center], linear.pixels[center + 1U], linear.pixels[center + 2U]};
    };
    auto const reflected = capture(frame, IndirectDebug::SpecularRadiance);
    EXPECT_NEAR(reflected[0], reference_red, .06F) << "The substrate response must modulate the off-screen emitter";
    EXPECT_GT(reflected[0], .3F);
    EXPECT_LT(reflected[0], .5F);
    // Independent green direct specular and blue emission make any change
    // outside the replaced lobe measurable. Keep nonzero red IBL on misses.
    world.environment.strength = 1.F;
    world.lights.front().properties.direction = {0, 0, -1};
    world.lights.front().properties.color = {0, 1, 0};
    world.lights.front().properties.intensity = .1F;
    world.sections.front().material.emission = {0, 0, .35F};
    for (float roughness : {.06F, .45F, .625F, .8F, 1.F}) {
        SCOPED_TRACE(roughness);
        world.sections.front().material.roughness = roughness;
        test::publish(viewer, world, true);
        auto const weights = capture(frame, IndirectDebug::SpecularWeights);
        EXPECT_NEAR(weights[0], 0.F, .001F);
        EXPECT_NEAR(weights[1], roughness <= .45F ? 1.F : (roughness >= .8F ? 0.F : .5F), .002F);
        EXPECT_NEAR(weights[0] + weights[1] + weights[2], 1.F, .00001F);
        auto const ray = capture(frame, IndirectDebug::None);
        auto const specular = capture(frame, IndirectDebug::SpecularRadiance);
        auto       control = frame;
        control.specular_indirect = scene::SpecularIndirect::ScreenSpace;
        auto const screen = capture(control, IndirectDebug::None);
        auto const environment = capture(control, IndirectDebug::SpecularRadiance);
        EXPECT_GT(environment[0], 0.F);
        EXPECT_NEAR(ray[2] - specular[2], .35F, .001F);
        EXPECT_GT(ray[1] - specular[1], 0.F);
        for (auto channel : {0U, 1U, 2U}) {
            EXPECT_NEAR(ray[channel] - specular[channel], screen[channel] - environment[channel], .002F)
                << "The direct and emitted terms must stay independent of the chosen source";
        }
        control.specular_indirect = scene::SpecularIndirect::Environment;
        auto const base = capture(control, IndirectDebug::None);
        EXPECT_FALSE(viewer.frame_plan().executes(Stage::Reflections));
        for (auto channel : {0U, 1U, 2U}) {
            EXPECT_NEAR(base[channel], screen[channel], .001F)
                << "The off-screen emitter is invisible to the screen tracer, so all environment energy must survive";
        }
        if (roughness >= .8F) {
            EXPECT_NEAR(ray[0], screen[0], .001F);
        }
    }
    // A black world hit still owns the lobe. A skipped sample has to
    // let the environment through, even at the exact same receiver.
    world.sections.front().material.roughness = .06F;
    world.sections.back().material.emission = {};
    world.sections.back().material.unlit = true;
    test::publish(viewer, world, true);
    frame.secondary.measure = true;
    auto const black = capture(frame, IndirectDebug::SpecularWeights);
    auto const hits = viewer.capture_secondary().glossy;
    // The unlit hit owns the reflection without evaluating direct lighting.
    EXPECT_EQ(hits.acquired, 0U);
    EXPECT_GT(hits.queries, hits.misses);
    EXPECT_NEAR(black[1], 1.F, .00001F);
    EXPECT_NEAR(capture(frame, IndirectDebug::SpecularRadiance)[0], 0.F, .0001F);
    auto sparse = frame;
    sparse.indirect_ray_budget = 1U;
    viewer.reset_surface_history();
    EXPECT_NEAR(capture(sparse, IndirectDebug::SpecularWeights)[2], 1.F, .00001F);
    auto const skipped = viewer.capture_secondary().glossy;
    EXPECT_LE(skipped.queries, 1U);
    EXPECT_LT(skipped.queries, hits.queries);
    EXPECT_GT(capture(sparse, IndirectDebug::SpecularRadiance)[0], 0.F);
    world.sections.pop_back();
    test::publish(viewer, world, true);
    auto const miss = capture(frame, IndirectDebug::SpecularWeights);
    auto const misses = viewer.capture_secondary().glossy;
    EXPECT_GT(misses.queries, 0U);
    EXPECT_EQ(misses.queries, misses.misses);
    EXPECT_EQ(misses.acquired, 0U);
    EXPECT_NEAR(miss[2], 1.F, .00001F);
    EXPECT_GT(capture(frame, IndirectDebug::SpecularRadiance)[0], 0.F);
    auto disabled = frame;
    disabled.specular_indirect = scene::SpecularIndirect::Off;
    // The remaining direct and emitted terms are green and blue.
    EXPECT_EQ(capture(disabled, IndirectDebug::None)[0], 0.F);
    EXPECT_FALSE(viewer.frame_plan().pass(Stage::Reflections).required);
    test::set_translation(world.sections.front(), {0, 0, 1});
    test::publish(viewer, world, false);
    auto const missing = capture(frame, IndirectDebug::SpecularWeights);
    EXPECT_EQ(viewer.frame_plan().specular.fallback, FrameFallback::RaySceneUnavailable);
    EXPECT_FALSE(viewer.frame_plan().effective.secondary.active());
    EXPECT_EQ(viewer.frame_plan().indirect.reflection_slots, 0U);
    EXPECT_NEAR(missing[2], 1.F, .00001F);
}

void verify_hidden_emitter(renderer::Renderer& viewer, scene::RenderWorldSnapshot const& world) {
    using namespace renderer;
    // The tilted mirror and the emitter face it reflects are both visible.
    // Test both MRT layouts and compare every linear pixel to its visible control.
    for (auto method : {scene::SpecularIndirect::ScreenSpace, scene::SpecularIndirect::RayTraced}) {
        SCOPED_TRACE(static_cast<int>(method));
        for (auto diffuse : {scene::DiffuseIndirect::Off, scene::DiffuseIndirect::ScreenSpace}) {
            FrameOptions frame{
                .technique = Technique::Off, .ambient_occlusion = false, .specular_indirect = method, .diffuse_indirect = diffuse};
            viewer.draw(world.camera, frame);
            auto const visible = viewer.capture_linear();
            auto const ids = viewer.capture_surface_ids().pixels;
            frame.surface_emission = false;
            viewer.draw(world.camera, frame);
            auto const hidden = viewer.capture_linear();
            float      reflected = 0.F;
            unsigned   emitters = 0;
            ASSERT_EQ(ids.size() * 4U, hidden.pixels.size());
            for (std::size_t i = 0; i < ids.size(); ++i) {
                auto const red = 4U * i;
                if (ids[i] == world.sections.front().id) {
                    reflected = std::max(reflected, visible.pixels[red]);
                    ASSERT_EQ(hidden.pixels[red], visible.pixels[red]);
                } else if (ids[i] == world.sections.back().id) {
                    ++emitters;
                    ASSERT_NEAR(visible.pixels[red] - hidden.pixels[red], 4.F, .001F);
                }
            }
            EXPECT_GT(reflected, .05F);
            EXPECT_GT(emitters, 0U);
        }
    }
}

void verify_visible_specular(renderer::Renderer& viewer, scene::RenderWorldSnapshot world) {
    using namespace renderer;
    // Keep a measurable diffuse term on the tilted receiver. The source remains
    // black metal emitting red. No direct lighting or camera fog in this fixture.
    world.sections.front().material.metallic = .5F;
    world.environment.strength = 1.F;
    FrameOptions screen{.ambient_occlusion = false, .specular_indirect = scene::SpecularIndirect::ScreenSpace};
    auto         ray = screen;
    ray.specular_indirect = scene::SpecularIndirect::RayTraced;
    auto ibl = screen;
    ibl.specular_indirect = scene::SpecularIndirect::Environment;
    auto const capture = [&](FrameOptions frame, IndirectDebug debug) {
        frame.indirect_debug = debug;
        viewer.draw(world.camera, frame);
        EXPECT_EQ(viewer.frame_plan().effective.indirect_debug, debug);
        if (debug != IndirectDebug::DiffuseRadiance) {
            EXPECT_EQ(viewer.frame_plan().effective.specular_indirect, frame.specular_indirect);
            EXPECT_EQ(viewer.frame_plan().executes(Stage::Reflections), frame.has_reflections());
        }
        return viewer.capture_linear().pixels;
    };
    for (auto fov : {world.camera.vertical_fov_degrees, 34.F}) {
        world.camera.vertical_fov_degrees = fov;
        SCOPED_TRACE(fov);
        for (auto roughness : {.06F, .625F, .9F}) {
            SCOPED_TRACE(roughness);
            world.sections.front().material.roughness = roughness;
            test::publish(viewer, world, true);
            auto const env = capture(ibl, IndirectDebug::SpecularRadiance);
            auto const diffuse = capture(ibl, IndirectDebug::DiffuseRadiance);
            auto const base = capture(ibl, IndirectDebug::None);
            for (auto method : {screen, ray}) {
                bool const world_ray = method.specular_indirect == scene::SpecularIndirect::RayTraced;
                SCOPED_TRACE(world_ray);
                auto const weights = capture(method, IndirectDebug::SpecularWeights);
                auto const specular = capture(method, IndirectDebug::SpecularRadiance);
                auto const lit = capture(method, IndirectDebug::None);
                unsigned   receivers = 0, reliable = 0;
                float      peak = 0.F;
                for (std::size_t i = 0; i < weights.size(); i += 4U) {
                    if (!(diffuse[i] > 0.F))
                        continue;
                    ++receivers;
                    float const confidence = weights[i + unsigned(world_ray)];
                    ASSERT_EQ(weights[i + unsigned(!world_ray)], 0.F);
                    ASSERT_NEAR(confidence + weights[i + 2U], 1.F, .001F);
                    if (roughness > .8F)
                        ASSERT_NEAR(confidence, 0.F, .001F);
                    for (auto j : {i, i + 1U, i + 2U}) {
                        ASSERT_NEAR(lit[j] - specular[j], diffuse[j], .002F);
                        ASSERT_NEAR(base[j] - env[j], diffuse[j], .002F);
                        if (!confidence)
                            ASSERT_NEAR(specular[j], env[j], .002F);
                    }
                    peak = std::max(peak, specular[i] - env[i]);
                    reliable += confidence > .85F && specular[i] > env[i] + .02F;
                }
                EXPECT_GT(receivers, 0U);
                if (roughness < .8F && (world_ray || fov != 34.F))
                    EXPECT_GT(peak, .01F);
                if (!world_ray && roughness < .45F && fov != 34.F)
                    EXPECT_GT(reliable, 0U);
            }
        }
    }
}

void verify_reflected_light(renderer::Renderer& viewer, scene::RenderWorldSnapshot world) {
    using namespace renderer;
    auto& wall = world.sections.back().material;
    wall.emission = {};
    wall.base_color = {1, 0, 0};
    wall.metallic = wall.specular_factor = 0;
    auto& lamp = world.lights.front().properties;
    lamp.direction = {-1, 0, 0};
    lamp.intensity = 10;
    lamp.shadows = false;
    test::publish(viewer, world, true);
    for (auto method : {scene::SpecularIndirect::ScreenSpace, scene::SpecularIndirect::RayTraced}) {
        FrameOptions frame{.technique = Technique::Off,
                           .ambient_occlusion = false,
                           .specular_indirect = method,
                           .diffuse_indirect = scene::DiffuseIndirect::Off};
        frame.transmission = false;
        frame.indirect_debug = IndirectDebug::SpecularRadiance;
        auto measure = [&] {
            viewer.draw(world.camera, frame);
            auto const image = viewer.capture_linear();
            auto const ids = viewer.capture_surface_ids();
            double     red = 0;
            for (unsigned i = 0; i < ids.pixels.size(); ++i)
                if (ids.pixels[i] == world.sections.front().id)
                    red += image.pixels[4 * i];
            return red;
        };
        auto const lit = measure();
        EXPECT_GT(lit, .1);
        auto const unmasked = viewer.capture_linear();
        auto const compare = [&](platform::LinearImage const& expected) {
            test::require_close_images(
                viewer.capture_linear(), expected, 3, [](float, float value) { return .002F * std::abs(value) + 1e-6F; },
                "Camera switches must preserve every channel of reflected illumination");
        };
        frame.direct_diffuse = false;
        EXPECT_NEAR(measure(), lit, .002 * lit + 1e-6);
        compare(unmasked);
        frame.direct_specular = false;
        auto const hidden = measure();
        std::cout << std::format("Reflection {} red={} hidden={}\n", static_cast<int>(method), lit, hidden);
        EXPECT_NEAR(lit, hidden, .002 * lit + 1e-6);
        compare(unmasked);
        frame.indirect_debug = IndirectDebug::None;
        EXPECT_NEAR(measure(), lit, .002 * lit + 1e-6);
        compare(unmasked);
        frame.indirect_debug = IndirectDebug::SpecularRadiance;
        frame.direct_diffuse = frame.direct_specular = true;
        lamp.intensity = 0;
        test::publish(viewer, world, true);
        EXPECT_EQ(measure(), 0.);
        world.environment.strength = 1;
        test::publish(viewer, world, true);
        frame.diffuse_indirect = scene::DiffuseIndirect::Environment;
        auto const ambient = measure();
        auto const full = viewer.capture_linear();
        frame.diffuse_indirect = scene::DiffuseIndirect::Off;
        auto const retained = measure();
        std::cout << std::format("Reflected environment {} red={} hidden={}\n", static_cast<int>(method), ambient, retained);
        EXPECT_GT(ambient, .1);
        EXPECT_NEAR(retained, ambient, .002 * ambient + 1e-6);
        compare(full);
        frame.environment_lighting = false;
        EXPECT_EQ(measure(), 0.);
        world.environment.strength = 0;
        lamp.intensity = 10;
        test::publish(viewer, world, true);
    }
}

void verify_reflections(renderer::Renderer& renderer) {
    auto document = test::world();
    document.camera.position = {0, 0, -6};
    document.lights.front().properties.intensity = 0;
    document.environment.strength = 0;

    auto mirror = test::section(document.sections.size() + 1);
    test::set_scale(mirror, {4, 3, 0.1f});
    mirror.material.roughness = 0.06f;
    mirror.material.base_color = {0.1f, 0.1f, 0.1f};
    mirror.material.metallic = 1.0f;
    document.sections.push_back(mirror);
    auto emitter = test::section(document.sections.size() + 1);
    test::set_translation(emitter, {0, 0, -8});
    test::set_scale(emitter, {4, 3, 0.1f});
    emitter.material.base_color = {0, 0, 0};
    emitter.material.metallic = 1.0f;
    emitter.material.emission = {4, 0, 0};
    document.sections.push_back(emitter);

    test::publish(renderer, document, true);
    renderer::FrameOptions frame;
    frame.output = renderer::Output::Reflections;
    frame.ambient_occlusion = false;
    const auto capture = [&] {
        renderer.draw(document.camera, frame);
        const auto  data = renderer.capture();
        const auto* pixel = data.data() + ((height / 2) * width + width / 2) * 4;
        return std::array{unsigned(pixel[0]), unsigned(pixel[1]), unsigned(pixel[2])};
    };
    frame.specular_indirect = scene::SpecularIndirect::ScreenSpace;
    const auto screen = capture();
    EXPECT_EQ(renderer.frame_plan().specular.effective, renderer::FrameProvider::ScreenSpaceReflections);
    frame.specular_indirect = scene::SpecularIndirect::RayTraced;
    const auto ray = capture();
    require(screen[0] < 5 && ray[0] > 140 && ray[1] < 24 && ray[2] < 24 &&
                renderer.frame_plan().specular.effective == renderer::FrameProvider::RayTracedReflections,
            "Only the ray provider sees the emitter behind the camera.");
    auto const raw = renderer.capture_linear(renderer::Output::Reflections);
    auto const center = ((height / 2) * width + width / 2) * 4U;
    require(raw.pixels[center] > 3.9F && raw.pixels[center + 3U] > .9F,
            "Reflection diagnostics must expose scene-linear radiance and confidence.");

    renderer::FrameOptions reference{
        .output = renderer::Output::PathReference, .reference_samples = 4U, .reference_bounces = 2U, .reference_samples_per_frame = 4.0F};
    renderer.draw(document.camera, reference);
    auto const transported = renderer.capture_linear(renderer::Output::PathReference);
    require(transported.pixels[center] > .3F && transported.pixels[center + 1U] < .01F && transported.pixels[center + 2U] < .01F,
            "Independent path transport must see the same off-screen red emitter through the glossy lobe.");
    verify_specular_ownership(renderer, document, transported.pixels[center]);

    document.environment.atmosphere.fog_base_height_m = 2;
    document.environment.atmosphere.fog_range_m = 1;
    auto const reflection_signal = [&](bool use_rays, float fog_density) {
        document.environment.atmosphere.fog_density_per_m = fog_density;
        test::publish(renderer, document, true);
        renderer::FrameOptions lighting{.ambient_occlusion = false};
        renderer.draw(document.camera, lighting);
        auto const base = renderer.capture_linear();
        lighting.specular_indirect = use_rays ? scene::SpecularIndirect::RayTraced : scene::SpecularIndirect::ScreenSpace;
        renderer.draw(document.camera, lighting);
        auto const composited = renderer.capture_linear();
        float      brightest = 0;
        for (unsigned y = height / 2 - 4; y <= height / 2 + 4; ++y) {
            for (unsigned x = width / 2 - 4; x <= width / 2 + 4; ++x) {
                auto const red = (y * width + x) * 4;
                brightest = std::max(brightest, composited.pixels[red] - base.pixels[red]);
            }
        }
        return brightest;
    };
    constexpr float density = 0.5F;
    auto const      check_atmosphere = [&](bool use_rays) {
        auto const clear = reflection_signal(use_rays, 0);
        require(clear > 0.05F, "The selected reflection provider must see the red emitter.");
        // The entire 1 m fog column lies below the 2 m base for all rays.
        // Zero environment strength removes airlight from the measurement.
        EXPECT_NEAR(reflection_signal(use_rays, density), clear * std::exp(-density), 0.002F)
            << (use_rays ? "Ray hit camera extinction" : "Screen hit's existing camera extinction");
    };
    check_atmosphere(true);

    // Tilt the mirror toward an off-axis emitter that is also visible onscreen.
    DirectX::XMStoreFloat4x4(&document.sections[0].transform, DirectX::XMMatrixScaling(4, 3, 0.1F) * DirectX::XMMatrixRotationY(-0.464F));
    test::set_scale(document.sections[1], {1, 2, 1});
    test::set_translation(document.sections[1], {2.2F, 0, -1.5F});
    check_atmosphere(false);

    auto const original = reflection_signal(false, 0.0F);
    verify_hidden_emitter(renderer, document);
    verify_visible_specular(renderer, document);
    verify_reflected_light(renderer, document);
    test::publish(renderer, document, true);
    auto tilted_normals = std::make_shared<assets::MeshAsset>(*document.sections[1].mesh);
    for (auto& vertex : tilted_normals->vertices) {
        if (vertex.normal.x < -.9F) {
            vertex.normal = {-.05F, 0.0F, -.99875F};
        }
    }
    document.sections[1].mesh = std::move(tilted_normals);
    // The modified left face still emits the same color. Its shading normal
    // now faces away from the reflection ray while its depth plane is unchanged.
    EXPECT_NEAR(reflection_signal(false, 0.0F), original, .002F);

    document.sections.pop_back();
    test::publish(renderer, document, true);
    require(capture()[0] < 5, "Deleting the emitter should invalidate its world reflection.");

    test::set_translation(document.sections.front(), {0.0F, 0.0F, 1.0F});
    test::publish(renderer, document, false);
    static_cast<void>(capture());
    require(renderer.frame_plan().specular == renderer::ProviderChoice{renderer::FrameProvider::RayTracedReflections,
                                                                       renderer::FrameProvider::Unavailable,
                                                                       renderer::FrameFallback::RaySceneUnavailable} &&
                !renderer.frame_plan().executes(renderer::Stage::Reflections),
            "Pure rays must report missing acceleration without substituting a screen trace.");
}

void verify_temporal(renderer::Renderer& renderer) {
    const auto level = scene::open_scene(test::lab_directory / "Lab.tproject");
    auto       document = scene::extract_render_world(level.document, level.assets);
    require(document.sections.size() == 7 && document.lights.size() == 2,
            "Opening the Lab project must resolve the Cornell startup Level.");
    test::publish(renderer, document, false);
    auto frame = renderer::frame_options(level.render_settings);
    frame.temporal_antialiasing = true;
    renderer.draw(document.camera, frame);
    require(renderer.temporal_pending(), "Enabling TAA should request history samples.");
    const auto initial = renderer.capture();
    for (unsigned sample = 1; sample < 8; ++sample) {
        renderer.draw(document.camera, frame);
    }
    require(!renderer.temporal_pending(), "A stationary camera should settle after eight frames.");
    require(initial != renderer.capture(), "Settling must change the jittered edge samples.");
    const auto linear = renderer.capture_linear();
    require(linear.width == width && linear.height == height && linear.pixels.size() == 4 * width * height,
            "Temporal history should provide linear HDR at viewport size.");

    document.sections.front().material.emission = {80, 30, 8};
    test::publish(renderer, document, false);
    renderer.draw(document.camera, frame);
    require(renderer.temporal_pending(), "A material edit should restart settling.");
    const auto first_after_edit = renderer.capture_linear().pixels;
    frame.temporal_antialiasing = false;
    renderer.draw(document.camera, frame);
    frame.temporal_antialiasing = true;
    renderer.draw(document.camera, frame);
    require(first_after_edit == renderer.capture_linear().pixels, "The first frame after an edit must match a fresh temporal history.");

    document.camera.position.x += 0.15f;
    renderer.draw(document.camera, frame);
    require(renderer.temporal_pending(), "Camera motion should restart settling.");
    frame.temporal_antialiasing = false;
    renderer.draw(document.camera, frame);
    require(!renderer.temporal_pending(), "Disabling TAA should stop settling.");
}

void verify_provider_fallback(renderer::Renderer& renderer) {
    using namespace renderer;
    auto  document = test::world();
    auto& box = document.sections.emplace_back(test::section(1));
    test::set_scale(box, {2, 2, 2});
    document.camera.position = {0, 0, -5};
    test::publish(renderer, document, false);

    FrameOptions options;
    options.technique = Technique::RayTraced;
    options.ray_ambient_occlusion = true;
    options.diffuse_indirect = scene::DiffuseIndirect::Probes;
    renderer.draw(document.camera, options);
    const auto plan = renderer.frame_plan();
    require(plan.available() && plan.visibility.fallback == FrameFallback::RaySceneUnavailable &&
                plan.occlusion.effective == FrameProvider::ScreenSpaceOcclusion && !plan.uses_probes,
            "The raster layout must remain renderable with explicit fallbacks when ray data is stale.");

    options.output = Output::PathReference;
    renderer.draw(document.camera, options);
    require(!renderer.frame_plan().available() && renderer.frame_plan().output_producer.fallback == FrameFallback::RaySceneUnavailable,
            "The reference preview must report unavailable ray data.");
    const auto cleared = renderer.capture();
    for (std::size_t index = 4; index < cleared.size(); ++index) {
        require(cleared[index] == cleared[index % 4], "An unavailable preview must clear the previously displayed image.");
    }

    test::publish(renderer, document, true);
    renderer.draw(document.camera, options);
    require(renderer.frame_plan().available() && renderer.path_samples() == 1 && renderer.capture() != cleared,
            "Publishing the requested ray scene must make the reference preview available.");
}

void verify_selection_overlay(renderer::Renderer& renderer) {
    using namespace renderer;
    auto document = test::world();
    document.camera.position = {0, 0, -5};
    auto& box = document.sections.emplace_back(test::section(1));
    test::set_scale(box, {2, 2, 2});
    const auto selection = test::bounds(box);
    test::publish(renderer, document, true);
    FrameOptions frame;
    frame.reference_samples = 1;
    for (const auto output : {Output::PathReference, Output::Depth, Output::Normals, Output::ShadowMap}) {
        frame.output = output;
        renderer.draw(document.camera, frame);
        const auto previous = renderer.capture();
        const auto reference = output == Output::PathReference ? renderer.capture_linear(output).pixels : std::vector<float>{};
        renderer.draw(document.camera, frame, FrameExecution::Wait, &selection);
        require((renderer.capture() != previous) == (output != Output::ShadowMap),
                "Selection outlines belong on camera outputs and stay clear of the shadow map view.");
        if (output == Output::PathReference) {
            require(renderer.path_samples() == 1 && renderer.capture_linear(output).pixels == reference,
                    "The selection outline must not alter scene-linear path samples.");
        }
    }
}
} // namespace

TEST(RendererReconstructionGpu, ReflectionTargetsFollowTheEffectiveProvider) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(width, height);
    auto world = test::world();
    world.camera.position = {0, 0, -5};
    world.sections = {test::section(1)};
    test::publish(viewer, world, false);
    FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false};
    auto const   draw = [&] {
        viewer.draw(world.camera, frame);
        device.wait_idle();
        return device.gpu_memory_snapshot().subsystem(graphics::MemorySubsystem::FrameTargets).allocated_bytes;
    };
    auto const environment = draw();
    auto const base = viewer.capture_linear();
    frame.specular_indirect = scene::SpecularIndirect::ScreenSpace;
    device.set_optional_resources_enabled(false);
    EXPECT_EQ(draw(), environment);
    EXPECT_EQ(viewer.frame_plan().specular.fallback, FrameFallback::SpecularResponseUnavailable);
    EXPECT_FALSE(viewer.frame_plan().executes(Stage::Reflections));
    EXPECT_EQ(viewer.capture_linear().pixels, base.pixels);

    device.set_optional_resources_enabled(true);
    EXPECT_GT(draw(), environment);
    EXPECT_TRUE(viewer.frame_plan().executes(Stage::Reflections));
    // Switch providers with a queued reflection draw still referencing the old targets.
    viewer.draw(world.camera, frame, FrameExecution::Queued);
    frame.specular_indirect = scene::SpecularIndirect::Environment;
    EXPECT_EQ(draw(), environment);
    EXPECT_EQ(viewer.capture_linear().pixels, base.pixels);
}

TEST(RendererReconstructionGpu, Contracts) {
    auto const         validate = tajs::test::validation();
    graphics::Device   device(validate);
    renderer::Renderer renderer(device, tajs::test::shader_assets());
    renderer.resize(width, height);
    verify_reflections(renderer);
    verify_temporal(renderer);
    verify_provider_fallback(renderer);
    verify_selection_overlay(renderer);
}
