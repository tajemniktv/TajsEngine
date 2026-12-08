#include "render_fixture.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace tajs;

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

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
    scene.sun.direction_to_light = {0, 0, -1};
    scene.sun.color = {1, 1, 1};
    scene.sun.illuminance = 0;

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
    scene.sun.illuminance = 5;
    const auto five_lux = capture() - dark;
    scene.sun.illuminance = 10;
    const auto ten_lux = capture() - dark;
    require(five_lux > 0.5f && std::abs(ten_lux / five_lux - 2.0f) < 0.02f,
            "Directional illuminance in lux must scale the linear receiver response.");

    scene.sun.illuminance = 0;
    scene::EvaluatedLocalLight point;
    point.entity = 2;
    point.position = {0, 0, -2.05f};
    point.properties.intensity = 20;
    point.properties.range = 10;
    point.properties.shadows = false;
    scene.local_lights.push_back(point);
    const auto at_two_meters = capture() - dark;
    scene.local_lights.back().position.z = -4.05f;
    const auto at_four_meters = capture() - dark;
    require(std::abs(at_two_meters / five_lux - 1.0f) < 0.02f,
            "20 candela at two meters must produce the same normal incidence response as five lux.");
    require(std::abs(at_two_meters / at_four_meters - 4.0f) < 0.04f,
            "Doubling the distance to a point light should divide illuminance by four.");

    scene.local_lights.back().properties.color = {1, 0, 0};
    const auto red = capture() - dark;
    require(std::abs(red / at_four_meters - 1.0f) < 0.02f, "Tinting a point light must preserve the authored photometric luminance.");

    scene.local_lights.pop_back();
    scene.sun.illuminance = 100'000;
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
    const auto level = scene::open_level(test::lab_level("Cornell.tlevel"));
    auto       scene = scene::extract_render_world(level.document, level.assets);
    for (auto& object : scene.sections) {
        object.transform._41 += 50.0f;
    }
    for (auto& light : scene.local_lights) {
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

int wmain(int argc, wchar_t** argv) {
    try {
        if (argc < 2) {
            throw std::invalid_argument("Provide the staged asset directory.");
        }
        bool warp = true;
        bool validate = false;
        for (int i = 2; i < argc; ++i) {
            const std::wstring_view option = argv[i];
            warp &= option != L"--hardware";
            validate |= option == L"--validate";
        }
        graphics::Device   device(warp, validate);
        renderer::Renderer renderer(device, argv[1]);
        renderer.resize(width, height);
        verify_photometry(renderer);
        verify_metric_camera(renderer);
        verify_probes(renderer);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
