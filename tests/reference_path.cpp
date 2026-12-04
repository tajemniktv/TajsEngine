#include "engine/renderer/frame/renderer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <format>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace tajs;

constexpr unsigned width = 96;
constexpr unsigned height = 64;
using Rgb = std::array<float, 3>;

void require(bool condition, const char *message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

class EnvironmentFixture {
public:
    EnvironmentFixture()
        : path_(std::filesystem::current_path() /
                (L"reference-path-" + std::to_wstring(GetCurrentProcessId()) + L".hdr")) {
        std::ofstream output(path_, std::ios::binary);
        output << "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y 1 +X 2\n";
        // RGBE decodes to each mantissa bin's midpoint. Both texels are identical.
        constexpr std::array<std::uint8_t, 8> pixels{128, 64, 16, 132, 128, 64, 16, 132};
        output.write(reinterpret_cast<const char *>(pixels.data()), pixels.size());
        output.close();
        require(static_cast<bool>(output), "Could not save reference HDR fixture.");
    }

    ~EnvironmentFixture() {
        std::error_code error;
        std::filesystem::remove(path_, error);
    }

    const std::filesystem::path &path() const { return path_; }

private:
    std::filesystem::path path_;
};

void check_shape(const platform::LinearImage &capture) {
    require(capture.width == width && capture.height == height && capture.pixels.size() == width * height * 4,
            "Reference readback must be screen-sized RGBA float data.");
    require(std::ranges::all_of(capture.pixels, [](float value) { return std::isfinite(value) && value >= 0; }),
            "Reference readback must contain finite nonnegative channels.");
}

void check_pixel(const platform::LinearImage &capture, unsigned x, unsigned y, Rgb expected) {
    const auto *pixel = capture.pixels.data() + (y * width + x) * 4;
    for (std::size_t channel = 0; channel < expected.size(); ++channel) {
        if (std::abs(pixel[channel] - expected[channel]) > 0.0001f) {
            throw std::runtime_error(std::format("Reference pixel ({}, {}) channel {} was {}, expected {}.",
                                                 x, y, channel, pixel[channel], expected[channel]));
        }
    }
    require(pixel[3] == 1.0f, "Reference output must carry opaque alpha.");
}

void run(const std::filesystem::path &assets, bool warp, bool validate) {
    graphics::Device device(nullptr, warp, validate);
    renderer::Renderer viewer(device, assets);
    viewer.resize(width, height);

    scene::SceneDocument document;
    document.directional_intensity = 0;
    document.camera.position = {0, 0, -6};
    auto &patch = document.objects.emplace_back();
    patch.id = scene::allocate_entity_id(document);
    patch.size = {4, 4, 0.1f};
    patch.material.emission = {2.5f, 0.5f, 0.125f};
    document.render_settings.reference_bounces = 1;
    document.render_settings.reference_samples = 4;

    auto frame = renderer::frame_options(document.render_settings);
    frame.output = renderer::Output::PathReference;
    // Exposure applies only to the display preview.
    frame.exposure_ev = 1.5f;
    const auto capture = [&] { return viewer.capture_linear(renderer::Output::PathReference); };
    const auto draw = [&] { viewer.draw(document.camera, frame); };

    viewer.set_scene(document, true);
    require(viewer.path_samples() == 0, "Initial reference history must be empty.");
    draw();
    require(viewer.path_samples() == 1, "The first draw should add one path sample.");
    auto first = capture();
    check_shape(first);
    check_pixel(first, width / 2, height / 2, {2.5f, 0.5f, 0.125f});

    for (unsigned frame_index = 0; frame_index < 5; ++frame_index) {
        draw();
    }
    require(viewer.path_samples() == 4, "Path history should stop at the requested sample count.");
    auto accumulated = capture();
    check_shape(accumulated);
    check_pixel(accumulated, width / 2, height / 2, {2.5f, 0.5f, 0.125f});

    auto &emission = document.objects.front().material.emission;
    emission = {0.25f, 1.25f, 3.0f};
    viewer.set_scene(document, true);
    require(viewer.path_samples() == 0, "An authored material edit should invalidate path history.");
    draw();
    require(viewer.path_samples() == 1, "A material edit should start a new running mean.");
    check_pixel(capture(), width / 2, height / 2, {0.25f, 1.25f, 3.0f});

    draw();
    require(viewer.path_samples() == 2, "The unchanged scene should keep accumulating.");
    document.camera.position.x = 0.25f;
    draw();
    require(viewer.path_samples() == 1, "Moving the camera should restart accumulation.");
    check_pixel(capture(), width / 2, height / 2, {0.25f, 1.25f, 3.0f});

    const EnvironmentFixture environment;
    document.objects.clear();
    document.environment.source = environment.path();
    document.environment.strength = 0.5f;
    document.environment.yaw_degrees = 37.0f;
    viewer.set_scene(document, true);
    require(viewer.path_samples() == 0, "Replacing geometry and environment should reset the path mean.");
    draw();
    draw();
    require(viewer.path_samples() == 2, "An empty geometry scene should still accumulate its HDR background.");
    auto sky = capture();
    check_shape(sky);
    for (const auto [x, y] : {std::pair{0u, 0u}, std::pair{width / 2, height / 2}, std::pair{width - 1, height - 1}}) {
        check_pixel(sky, x, y, {4.015625f, 2.015625f, 0.515625f});
    }
}

} // namespace

int wmain(int argc, wchar_t **argv) {
    try {
        if (argc < 2) {
            throw std::invalid_argument("Provide the staged asset directory.");
        }
        bool warp = true;
        bool validate = false;
        for (int index = 2; index < argc; ++index) {
            const std::wstring_view option = argv[index];
            if (option == L"--hardware") {
                warp = false;
            } else if (option == L"--validate") {
                validate = true;
            } else {
                throw std::invalid_argument("Unknown reference-path test option.");
            }
        }
        run(argv[1], warp, validate);
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
