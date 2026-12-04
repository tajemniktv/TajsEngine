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

double linear_sum(const platform::LinearImage &image) {
    double sum = 0;
    for (std::size_t i = 0; i < image.pixels.size(); i += 4) {
        for (unsigned channel = 0; channel < 3; ++channel) {
            const auto value = image.pixels[i + channel];
            require(std::isfinite(value) && value >= 0, "Lighting should stay finite and nonnegative.");
            sum += value;
        }
    }
    return sum;
}

void run(const std::filesystem::path &assets, bool warp, bool validate) {
    auto doc = scene::read_scene(assets / "cornell.scene");
    const auto luminaires = static_cast<unsigned>(std::ranges::count_if(doc.objects,
        [](const auto &object) { return scene::is_local_light(object.shape); }));
    require(luminaires == 2 && doc.directional_intensity == 0, "Cornell fixture must exercise both local light kinds.");

    graphics::Device device(nullptr, warp, validate);
    renderer::Renderer renderer(device, assets);
    renderer.resize(160, 120);
    auto frame = renderer::frame_options(doc.render_settings);
    frame.ambient_occlusion = false;
    const auto capture = [&](const scene::SceneDocument &scene, renderer::Technique technique) {
        frame.technique = technique;
        renderer.set_scene(scene, technique == renderer::Technique::RayTraced);
        renderer.draw(scene.camera, frame);
        return linear_sum(renderer.capture_linear());
    };

    auto unlit = doc;
    for (auto &object : unlit.objects) {
        if (scene::is_local_light(object.shape)) {
            object.light.intensity = 0;
        }
    }
    auto no_shadows = doc;
    for (auto &object : no_shadows.objects) {
        object.light.shadows = false;
    }

    for (const auto technique : {renderer::Technique::Hard, renderer::Technique::RayTraced}) {
        const auto dark = capture(unlit, technique);
        const auto shadowed = capture(doc, technique);
        const auto unshadowed = capture(no_shadows, technique);
        require(shadowed > dark * 1.08, "Point and spot lights must contribute HDR radiance.");
        require(unshadowed > shadowed * 1.005, "Disabling local-light shadows should reveal blocked radiance.");
    }

    renderer.set_scene(doc, true);
    frame.output = renderer::Output::Occlusion;
    frame.ray_ambient_occlusion = true;
    frame.ao_radius = 0.9f;
    frame.ao_intensity = 1;
    renderer.draw(doc.camera, frame);
    const auto contact = renderer.capture();
    frame.ao_intensity = 0;
    renderer.draw(doc.camera, frame);
    const auto open = renderer.capture();
    require(std::ranges::all_of(open, [](std::uint8_t value) { return value == 255; }),
            "Zero-strength ray AO should return full ambient visibility.");
    require(std::ranges::count_if(contact, [](std::uint8_t value) { return value < 220; }) > 200,
            "Ray AO should detect near-field blockers in the Cornell room.");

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
        run(argv[1], warp, validate);
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
