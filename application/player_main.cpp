#include "application/commands.h"
#include "application/play_window.h"

#include "engine/assets/derived_data_preferences.h"
#include "engine/graphics/d3d12/device.h"
#include "engine/platform/native_file_transaction.h"
#include "engine/project/native_project.h"
#include "engine/renderer/frame/frame_pipelines.h"
#include "engine/renderer/geometry/render_resources.h"
#include "engine/runtime/play_preview.h"

#include <filesystem>
#include <format>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using tajs::graphics::ValidationMode;
constexpr std::string_view usage = "Usage: TajsPlayer --open PROJECT.tproject [--frames N] [--warp] [--validate[=api|gpu]]\n"
                                   "  --validate=api  Check D3D12 API usage.\n"
                                   "  --validate      Also validate GPU access. First use can take minutes (same as --validate=gpu).\n";

struct PlayerOptions {
    std::filesystem::path project;
    unsigned              frame_limit = 0;
    bool                  warp = false;
    ValidationMode        validation = ValidationMode::Default;
};

unsigned parse_frame_limit(std::wstring_view const value) {
    unsigned frames = 0;
    for (wchar_t const character : value) {
        if (character < L'0' || character > L'9') {
            throw std::invalid_argument("--frames requires a positive integer.");
        }
        auto const digit = static_cast<unsigned>(character - L'0');
        if (frames > (std::numeric_limits<unsigned>::max() - digit) / 10U) {
            throw std::invalid_argument("--frames exceeds the supported range.");
        }
        frames = frames * 10U + digit;
    }
    if (frames == 0) {
        throw std::invalid_argument("--frames requires a positive integer.");
    }
    return frames;
}

PlayerOptions parse_options(int const argc, wchar_t** argv) {
    PlayerOptions options;
    for (int i = 1; i < argc; ++i) {
        std::wstring_view const arg = argv[i];
        if (arg == L"--open" && options.project.empty() && i + 1 < argc) {
            options.project = argv[++i];
        } else if (arg == L"--frames" && options.frame_limit == 0 && i + 1 < argc) {
            options.frame_limit = parse_frame_limit(argv[++i]);
        } else if (arg == L"--warp" && !options.warp) {
            options.warp = true;
        } else if (arg == L"--validate=api" && options.validation == ValidationMode::Default) {
            options.validation = ValidationMode::Api;
        } else if ((arg == L"--validate" || arg == L"--validate=gpu") && options.validation == ValidationMode::Default) {
            options.validation = ValidationMode::Gpu;
        } else {
            throw std::invalid_argument("Invalid player command line.");
        }
    }
    if (!tajs::scene::is_native_project(options.project)) {
        throw std::invalid_argument("--open requires a native .tproject file.");
    }
    return options;
}

} // namespace

int wmain(int const argc, wchar_t** argv) {
    if (argc == 2 && std::wstring_view(argv[1]) == L"--help") {
        std::cout << usage;
        return 0;
    }
    PlayerOptions options;
    try {
        options = parse_options(argc, argv);
    } catch (std::invalid_argument const& error) {
        std::cerr << "TajsPlayer: " << error.what() << '\n' << usage;
        return 2;
    }

    try {
        tajs::assets::initialize_derived_data_preferences();
        auto const                 opened = tajs::scene::open_scene(options.project);
        tajs::runtime::PlaySession session(opened.document, opened.assets, opened.render_settings);
        tajs::graphics::Device     device(options.warp, options.validation);
        auto const                 resources =
            std::make_shared<tajs::renderer::RenderResources>(device, std::make_shared<tajs::renderer::FramePipelineWorker>());
        tajs::runtime::PlayPreview preview(session);
        auto const                 frames =
            tajs::application::run_play_window(preview, tajs::application::runtime_assets(), resources, nullptr, options.frame_limit);
        auto const& camera = session.world().camera;
        std::cout << std::format("TajsPlayer frames={} camera=({},{},{}) yaw={} pitch={}\n", frames, camera.position.x, camera.position.y,
                                 camera.position.z, camera.yaw, camera.pitch);
        if (options.frame_limit != 0 && frames != options.frame_limit) {
            std::cerr << "TajsPlayer exited before reaching its frame limit.\n";
            return 1;
        }
        return 0;
    } catch (std::exception const& error) {
        std::cerr << std::format("TajsPlayer [{}]: {}\n", tajs::project::native_files::path_text(options.project), error.what());
        return 1;
    }
}
