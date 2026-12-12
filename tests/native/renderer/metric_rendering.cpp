#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace tajs;

using tajs::test::require;

constexpr unsigned    width = 81;
constexpr unsigned    height = 61;
constexpr std::size_t center_rgba_offset = ((static_cast<std::size_t>(height) / 2) * width + width / 2) * 4;

std::span<const float> center_rgb(const platform::LinearImage& image) { return std::span(image.pixels).subspan(center_rgba_offset, 3); }

float luminance(const platform::LinearImage& image) {
    const auto color = center_rgb(image);
    return 0.2126f * color[0] + 0.7152f * color[1] + 0.0722f * color[2];
}

void verify_photometry(renderer::Renderer& renderer) {
    auto scene = test::world();
    scene.camera.position = {0, 0, -6};
    scene.lights.front().properties.direction = {0, 0, -1};
    scene.lights.front().properties.color = {1, 1, 1};
    scene.lights.front().properties.intensity = 0;

    auto receiver = test::section(1);
    test::set_scale(receiver, {3, 3, 0.1f});
    receiver.material.base_color = {0.6f, 0.6f, 0.6f};
    scene.sections.push_back(receiver);

    renderer::FrameOptions frame;
    frame.ambient_occlusion = false;
    const auto capture = [&] {
        test::publish(renderer, scene, false);
        renderer.draw(scene.camera, frame);
        return luminance(renderer.capture_linear());
    };
    const auto dark = capture();
    scene.lights.front().properties.intensity = 5;
    const auto five_lux = capture() - dark;
    scene.lights.front().properties.intensity = 10;
    const auto ten_lux = capture() - dark;
    require(five_lux > 0.5f && std::abs(ten_lux / five_lux - 2.0f) < 0.02f,
            "Directional illuminance in lux must scale the linear receiver response.");

    scene.lights.front().properties.intensity = 0;
    scene::EvaluatedLight point;
    point.entity = 2;
    point.position = {0, 0, -2.05f};
    point.properties.intensity = 20;
    point.properties.range = 10;
    point.properties.shadows = false;
    scene.lights.push_back(point);
    const auto at_two_meters = capture() - dark;
    scene.lights.back().position.z = -4.05f;
    const auto at_four_meters = capture() - dark;
    require(std::abs(at_two_meters / five_lux - 1.0f) < 0.02f,
            "20 candela at two meters must produce the same normal incidence response as five lux.");
    require(std::abs(at_two_meters / at_four_meters - 4.0f) < 0.04f,
            "Doubling the distance to a point light should divide illuminance by four.");

    scene.lights.back().properties.color = {1, 0, 0};
    const auto red = capture() - dark;
    require(std::abs(red / at_four_meters - 1.0f) < 0.02f, "Tinting a point light must preserve the authored photometric luminance.");

    scene.lights.pop_back();
    scene.lights.front().properties.intensity = 100'000;
    scene.sections.front().material.metallic = 1;
    scene.sections.front().material.roughness = 0.05f;
    const auto daylight = capture();
    require(std::isfinite(daylight) && daylight > 65504, "A bright mirror highlight should survive the FP32 lighting capture.");
    frame.exposure_ev = -24;
    require(capture() == daylight, "Exposure compensation must leave the scene-linear capture unchanged.");
}

void verify_metric_camera(renderer::Renderer& renderer) {
    auto scene = test::world();
    scene.camera.position = {};
    scene.camera.near_distance_m = 0.001f;
    scene.camera.far_distance_m = 0.1f;
    auto object = test::section(1);
    test::set_translation(object, {0, 0, 0.02f});
    test::set_scale(object, {0.004f, 0.004f, 0.004f});
    scene.sections.push_back(object);
    renderer::FrameOptions frame;
    frame.output = renderer::Output::Depth;
    const auto center = [&] {
        test::publish(renderer, scene, false);
        renderer.draw(scene.camera, frame);
        return renderer.capture()[center_rgba_offset];
    };
    require(center() > 100, "A four-millimeter object should render in the close metric camera.");

    scene.camera.near_distance_m = 1;
    scene.camera.far_distance_m = 4000;
    test::set_translation(scene.sections.front(), {0, 0, 2000});
    test::set_scale(scene.sections.front(), {150, 150, 30});
    require(center() > 10, "Geometry two kilometers away should render inside the authored clip planes.");
}

void verify_probes(renderer::Renderer& renderer) {
    const auto level = scene::open_scene(test::lab_level("Cornell.tscene"));
    auto       scene = scene::extract_render_world(level.document, level.assets);
    for (auto& object : scene.sections) {
        object.transform._41 += 50.0f;
    }
    for (auto& light : scene.lights) {
        light.position.x += 50.0f;
    }
    scene.camera.position.x += 50.0f;
    test::publish(renderer, scene, true);
    auto frame = renderer::frame_options(level.render_settings);
    frame.output = renderer::Output::ProbeDiffuse;
    frame.probe_updates_per_frame = 64U;
    auto const finish_probes = [&] {
        unsigned frames = 0U;
        while (renderer.probes_pending() != 0U) {
            require(++frames <= 8U, "The translated probe cache must converge within its bounded update schedule.");
            renderer.draw(scene.camera, frame);
        }
    };
    frame.probe_strength = 0;
    renderer.draw(scene.camera, frame);
    const auto disabled = renderer.capture();
    require(disabled[center_rgba_offset] < 5, "Zero-strength diffuse probes should publish black diffuse radiance.");
    frame.probe_strength = 1;
    renderer.draw(scene.camera, frame);
    finish_probes();
    const auto lit = renderer.capture();
    require(lit != disabled, "The world probes should contribute diffuse lighting to the Lab.");
    renderer.draw(scene.camera, frame);
    require(lit == renderer.capture(), "A static probe cache should reproduce the same image.");
    require(renderer.timings().stage(renderer::Stage::Probes) == 0, "A static probe update should be skipped after publication.");
    require(renderer.timings().stage(renderer::Stage::Shadow) == 0,
            "Unchanged light transforms and casters should reuse their shadow maps.");

    for (auto& object : scene.sections) {
        object.material.emission = {80, 11, 3};
    }
    test::publish(renderer, scene, true);
    renderer.draw(scene.camera, frame);
    require(renderer.timings().stage(renderer::Stage::Probes) > 0, "A material-only radiance edit must schedule new probe rays.");
    finish_probes();
    require(renderer.capture() != lit, "A material-only radiance edit must regenerate the translated probe grid.");
    require(renderer.timings().stage(renderer::Stage::Shadow) == 0,
            "A material-only emission edit must keep unchanged shadow maps cached.");
}
} // namespace

TEST(RendererMetricRenderingGpu, Contracts) {
    bool               warp = tajs::test::use_warp();
    bool               validate = tajs::test::validation() == graphics::ValidationMode::Gpu;
    graphics::Device   device(warp, validate);
    renderer::Renderer renderer(device, tajs::test::shader_assets());
    renderer.resize(width, height);
    verify_photometry(renderer);
    verify_metric_camera(renderer);
    verify_probes(renderer);
}

TEST(RendererMetricRenderingGpu, EyeAdaptation) {
    graphics::Device   device(test::use_warp(), test::validation() == graphics::ValidationMode::Gpu);
    renderer::Renderer viewer(device, test::shader_assets());
    viewer.resize(width, height);
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    world.environment.strength = 0;
    world.lights.front().properties.intensity = 0;
    auto panel = test::section(1);
    test::set_scale(panel, {40, 40, 0.1F});
    panel.material.emission = {30, 30, 30};
    world.sections.push_back(panel);
    test::publish(viewer, world, false);

    renderer::FrameOptions frame;
    frame.ambient_occlusion = false;
    frame.technique = renderer::Technique::Off;
    auto const display = [&] {
        viewer.draw(world.camera, frame);
        return viewer.capture();
    };
    auto const fixed = display();
    auto const linear = viewer.capture_linear();
    frame.eye_adaptation = true;
    frame.dark_half_life_s = 60.F;
    auto const adapted = display();
    // At 30 cd/m², middle gray maps to sRGB(0.18 / 1.18), or 109 in UNORM8.
    // Allow two levels for the fractional histogram and display quantization.
    EXPECT_NEAR(adapted[center_rgba_offset], 109, 2);
    EXPECT_GT(fixed[center_rgba_offset], 245);
    EXPECT_EQ(viewer.capture_linear().pixels, linear.pixels);
    frame.exposure_ev = 1;
    EXPECT_NEAR(display()[center_rgba_offset], 141, 2);
    frame.exposure_ev = 0;

    // Camera motion and ordinary scene publication preserve the live meter.
    world.sections.front().material.emission = {0.003F, 0, 0};
    test::publish(viewer, world, true);
    viewer.camera_moved();
    EXPECT_LT(display()[center_rgba_offset], 2);
    viewer.reset_surface_history();
    frame.low_light_desaturation = 1.F;
    auto const dim = display();
    EXPECT_GT(dim[center_rgba_offset], 5);
    EXPECT_EQ(dim[center_rgba_offset], dim[center_rgba_offset + 1]);
    frame.low_light_desaturation = 0.F;
    auto const colored = display();
    EXPECT_GT(colored[center_rgba_offset], dim[center_rgba_offset]);
    EXPECT_EQ(colored[center_rgba_offset + 1], 0);

    // Temporal, denoised and cached path lighting must all meter the exact
    // resolved image. The raw reference keeps its fixed exposure.
    frame.temporal_antialiasing = true;
    EXPECT_NEAR(display()[center_rgba_offset], colored[center_rgba_offset], 2);
    frame.temporal_antialiasing = false;
    frame.path_transport = true;
    frame.reference_samples = 1;
    frame.reference_bounces = 1;
    frame.reference_denoise = true;
    EXPECT_NEAR(display()[center_rgba_offset], colored[center_rgba_offset], 2);
    frame.reference_denoise = false;
    EXPECT_NEAR(display()[center_rgba_offset], colored[center_rgba_offset], 2);
    EXPECT_FALSE(viewer.frame_plan().executes(renderer::Stage::Reference));
    frame.output = renderer::Output::PathReference;
    EXPECT_LT(display()[center_rgba_offset], colored[center_rgba_offset]);
    EXPECT_FALSE(viewer.frame_plan().executes(renderer::Stage::EyeAdaptation));
}
