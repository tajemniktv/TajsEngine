#include "tools/capture/capture.h"
#include "engine/platform/image.h"
#include "engine/platform/png.h"
#include "lab_fixture.h"

#include <objbase.h>

#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <utility>

namespace {
void verify_png_in_mta(const std::filesystem::path& target) {
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {
        throw std::runtime_error("Could not initialize the capture test's multithreaded COM apartment.");
    }
    struct Uninitialize {
        ~Uninitialize() { CoUninitialize(); }
    } com;

    const std::vector<std::uint8_t> pixel{23, 71, 119, 255};
    tajs::platform::write_png(target, 1, 1, pixel);
    APTTYPE          apartment{};
    APTTYPEQUALIFIER qualifier{};
    if (FAILED(CoGetApartmentType(&apartment, &qualifier)) || apartment != APTTYPE_MTA) {
        throw std::runtime_error("PNG export must leave the caller's COM apartment active.");
    }
    std::ifstream                   input(target, std::ios::binary);
    const std::vector<std::uint8_t> encoded(std::istreambuf_iterator<char>(input), {});
    const auto                      decoded = tajs::platform::decode_texture_image(encoded);
    if (decoded.width != 1 || decoded.height != 1 || decoded.pixels != pixel) {
        throw std::runtime_error("A PNG exported from a multithreaded COM apartment must round-trip its pixels.");
    }
}
}

int wmain(int argc, wchar_t** argv) {
    using namespace tajs;
    using namespace renderer;
    try {
        if (argc != 3) {
            throw std::runtime_error("Expected the shader assets and output directories.");
        }
        const std::filesystem::path assets = argv[1];
        const std::filesystem::path output = argv[2];
        const auto                  report = capture::capture_batch(
            {
                .input = test::lab_level("Fixture.tlevel"),
                .capture_directory = output,
                .warp = true,
                .gpu_frustum_culling = false,
                .linear_capture = true,
                .publish_ray_scene = false,
                .width = 32,
                .height = 24,
                .output = Output::Lighting,
                .technique = Technique::RayTraced,
            },
            assets);
        if (report.scenes.size() != 1 || report.scenes.front().captures.size() != 1) {
            throw std::runtime_error("Expected one captured frame for the shadow fixture.");
        }
        const auto& frame = report.scenes.front().captures.front();
        if (frame.plan.visibility !=
                ProviderChoice{FrameProvider::RayTracedShadows, FrameProvider::HardShadows, FrameFallback::RaySceneUnavailable} ||
            !frame.plan.executes(Stage::Shadow) || !frame.plan.executes(Stage::Visibility)) {
            throw std::runtime_error("The capture must report its executed raster fallback.");
        }
        if (frame.plan.pass(Stage::Culling).required || frame.timings.measured(Stage::Culling)) {
            throw std::runtime_error("Disabled culling must not appear as a measured pass.");
        }
        if (std::filesystem::file_size(frame.display) == 0 || std::filesystem::file_size(frame.linear) == 0) {
            throw std::runtime_error("Expected readable display and linear artifacts.");
        }
        const auto display_contents = [&] {
            std::ifstream image(frame.display, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(image), std::istreambuf_iterator<char>{});
        };
        const auto original_png = display_contents();
        const auto require_invalid_png = [&](unsigned width, unsigned height, std::vector<std::uint8_t> rgba) {
            try {
                platform::write_png(frame.display, width, height, std::move(rgba));
            } catch (const std::invalid_argument&) {
                if (display_contents() != original_png) {
                    throw std::runtime_error("An invalid PNG write changed the existing capture.");
                }
                return;
            }
            throw std::runtime_error("The PNG writer accepted invalid dimensions or pixels.");
        };
        require_invalid_png(1, 1, {1, 2, 3});
        require_invalid_png(std::numeric_limits<unsigned>::max(), 1, {1, 2, 3, 4});
        verify_png_in_mta(output / "mta.png");
        std::ofstream json(output / "capture.json", std::ios::binary | std::ios::trunc);
        json.exceptions(std::ios::failbit | std::ios::badbit);
        capture::write_capture_report(json, report);
        json.close();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
