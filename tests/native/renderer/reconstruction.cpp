#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace tajs;

using tajs::test::require;

constexpr unsigned width = 99;
constexpr unsigned height = 67;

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
    const auto screen = capture();
    frame.hybrid_reflections = true;
    const auto hybrid = capture();
    frame.hybrid_reflections = false;
    frame.ray_reflections = true;
    const auto rays = capture();
    require(screen[0] < 5 && hybrid[0] > 140 && hybrid[1] < 24 && hybrid[2] < 24 && rays == hybrid &&
                renderer.frame_plan().reflections.effective == renderer::FrameProvider::RayTracedReflections,
            "The hybrid fallback and pure ray provider must both see the emitter behind the camera.");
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

    document.environment.atmosphere.fog_base_height_m = 2;
    document.environment.atmosphere.fog_range_m = 1;
    auto const reflection_signal = [&](bool use_hybrid, float fog_density) {
        document.environment.atmosphere.fog_density_per_m = fog_density;
        test::publish(renderer, document, true);
        renderer::FrameOptions lighting{.ambient_occlusion = false, .hybrid_reflections = use_hybrid};
        renderer.draw(document.camera, lighting);
        auto const base = renderer.capture_linear();
        lighting.screen_reflections = true;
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
    auto const      check_atmosphere = [&](bool use_hybrid) {
        auto const clear = reflection_signal(use_hybrid, 0);
        require(clear > 0.05F, "The selected reflection provider must see the red emitter.");
        // The entire 1 m fog column lies below the 2 m base for all rays.
        // Zero environment strength removes airlight from the measurement.
        EXPECT_NEAR(reflection_signal(use_hybrid, density), clear * std::exp(-density), 0.002F)
            << (use_hybrid ? "World fallback camera extinction" : "Screen hit's existing camera extinction");
    };
    check_atmosphere(true);

    // Tilt the mirror toward an off-axis emitter that is also visible onscreen.
    DirectX::XMStoreFloat4x4(&document.sections[0].transform, DirectX::XMMatrixScaling(4, 3, 0.1F) * DirectX::XMMatrixRotationY(-0.464F));
    test::set_scale(document.sections[1], {1, 2, 1});
    test::set_translation(document.sections[1], {2.2F, 0, -1.5F});
    check_atmosphere(false);

    auto const original = reflection_signal(false, 0.0F);
    auto       tilted_normals = std::make_shared<assets::MeshAsset>(*document.sections[1].mesh);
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
    require(renderer.frame_plan().reflections == renderer::ProviderChoice{renderer::FrameProvider::RayTracedReflections,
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
    options.diffuse_probes = true;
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

TEST(RendererReconstructionGpu, Contracts) {
    bool               warp = tajs::test::use_warp();
    bool               validate = tajs::test::validation() == graphics::ValidationMode::Gpu;
    graphics::Device   device(warp, validate);
    renderer::Renderer renderer(device, tajs::test::shader_assets());
    renderer.resize(width, height);
    verify_reflections(renderer);
    verify_temporal(renderer);
    verify_provider_fallback(renderer);
    verify_selection_overlay(renderer);
}
