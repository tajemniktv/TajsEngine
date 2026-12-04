#include "engine/renderer/frame/renderer.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace tajs;

void require(bool condition, const char *message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

constexpr unsigned width = 81;
constexpr unsigned height = 61;

std::span<const float> center_rgb(const platform::LinearImage &image) {
    return std::span(image.pixels).subspan(((height / 2) * width + width / 2) * 4, 3);
}

float luminance(const platform::LinearImage &image) {
    const auto color = center_rgb(image);
    return 0.2126f * color[0] + 0.7152f * color[1] + 0.0722f * color[2];
}

void verify_photometry(renderer::Renderer &renderer) {
    scene::SceneDocument scene;
    scene.camera.position = {0, 0, -6};
    scene.direction_to_light = {0, 0, -1};
    scene.directional_color = {1, 1, 1};
    scene.directional_intensity = 0;

    scene::SceneObject receiver;
    receiver.id = scene::allocate_entity_id(scene);
    receiver.size = {3, 3, 0.1f};
    receiver.material.base_color = {0.6f, 0.6f, 0.6f};
    scene.objects.push_back(receiver);

    auto frame = renderer::frame_options(scene.render_settings);
    frame.ambient_occlusion = false;
    const auto capture = [&] {
        renderer.set_scene(scene, false);
        renderer.draw(scene.camera, frame);
        return luminance(renderer.capture_linear());
    };
    const auto dark = capture();
    scene.directional_intensity = 5;
    const auto five_lux = capture() - dark;
    scene.directional_intensity = 10;
    const auto ten_lux = capture() - dark;
    require(five_lux > 0.5f && std::abs(ten_lux / five_lux - 2.0f) < 0.02f,
            "Directional illuminance in lux must scale the linear receiver response.");

    scene.directional_intensity = 0;
    scene::SceneObject point;
    point.id = scene::allocate_entity_id(scene);
    point.shape = scene::Shape::PointLight;
    point.position = {0, 0, -2.05f};
    point.light.intensity = 20;
    point.light.range = 10;
    point.light.shadows = false;
    scene.objects.push_back(point);
    const auto at_two_meters = capture() - dark;
    scene.objects.back().position.z = -4.05f;
    const auto at_four_meters = capture() - dark;
    require(std::abs(at_two_meters / five_lux - 1.0f) < 0.02f,
            "20 candela at two meters must produce the same normal incidence response as five lux.");
    require(std::abs(at_two_meters / at_four_meters - 4.0f) < 0.04f,
            "Doubling the distance to a point light should divide illuminance by four.");

    scene.objects.back().light.color = {1, 0, 0};
    const auto red = capture() - dark;
    require(std::abs(red / at_four_meters - 1.0f) < 0.02f,
            "Tinting a point light must preserve the authored photometric luminance.");

    scene.objects.pop_back();
    scene.directional_intensity = 100'000;
    scene.objects.front().material.metallic = 1;
    scene.objects.front().material.roughness = 0.05f;
    const auto daylight = capture();
    require(std::isfinite(daylight) && daylight > 65504,
            "A bright mirror highlight should survive the FP32 lighting capture.");
    frame.exposure_ev = -24;
    require(capture() == daylight, "Exposure compensation must leave the scene-linear capture unchanged.");
}

void verify_metric_camera(renderer::Renderer &renderer) {
    scene::SceneDocument scene;
    scene.camera.position = {};
    scene.camera.near_distance_m = 0.001f;
    scene.camera.far_distance_m = 0.1f;
    scene::SceneObject object;
    object.id = scene::allocate_entity_id(scene);
    object.position = {0, 0, 0.02f};
    object.size = {0.004f, 0.004f, 0.004f};
    scene.objects.push_back(object);
    auto frame = renderer::frame_options(scene.render_settings);
    frame.output = renderer::Output::Depth;
    const auto center = [&] {
        renderer.set_scene(scene, false);
        renderer.draw(scene.camera, frame);
        return renderer.capture()[((height / 2) * width + width / 2) * 4];
    };
    require(center() > 100, "A four-millimeter object should render in the close metric camera.");

    scene.camera.near_distance_m = 1;
    scene.camera.far_distance_m = 4000;
    scene.objects.front().position = {0, 0, 2000};
    scene.objects.front().size = {150, 150, 30};
    require(center() > 10, "Geometry two kilometers away should render inside the authored clip planes.");
}

void verify_probes(renderer::Renderer &renderer, const std::filesystem::path &assets) {
    auto scene = scene::read_scene(assets / "lab.tajsproject");
    for (auto &object : scene.objects) {
        object.position.x += 50.0f;
    }
    scene.camera.position.x += 50.0f;
    renderer.set_scene(scene, true);
    auto frame = renderer::frame_options(scene.render_settings);
    frame.output = renderer::Output::ProbeDiffuse;
    frame.probe_strength = 0;
    renderer.draw(scene.camera, frame);
    const auto disabled = renderer.capture();
    require(disabled[((height / 2) * width + width / 2) * 4] < 5,
            "Zero-strength diffuse probes should publish black diffuse radiance.");
    frame.probe_strength = 1;
    renderer.draw(scene.camera, frame);
    const auto lit = renderer.capture();
    require(lit != disabled, "The world probes should contribute diffuse lighting to the Lab.");
    renderer.draw(scene.camera, frame);
    require(lit == renderer.capture(), "A static probe cache should reproduce the same image.");
    require(renderer.timings().stage(renderer::Stage::Probes) == 0,
            "A static probe update should be skipped after publication.");
    require(renderer.timings().stage(renderer::Stage::Shadow) == 0,
            "Unchanged light transforms and casters should reuse their shadow maps.");

    for (auto &object : scene.objects) {
        if (!scene::is_local_light(object.shape)) {
            object.material.emission = {80, 11, 3};
        }
    }
    renderer.set_scene(scene, true);
    renderer.draw(scene.camera, frame);
    require(renderer.timings().stage(renderer::Stage::Probes) > 0 && renderer.capture() != lit,
            "A material-only radiance edit must regenerate the translated probe grid.");
    require(renderer.timings().stage(renderer::Stage::Shadow) == 0,
            "A material-only emission edit must keep unchanged shadow maps cached.");
}
} // namespace

int wmain(int argc, wchar_t **argv) {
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
        graphics::Device device(nullptr, warp, validate);
        renderer::Renderer renderer(device, argv[1]);
        renderer.resize(width, height);
        verify_photometry(renderer);
        verify_metric_camera(renderer);
        verify_probes(renderer, argv[1]);
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
