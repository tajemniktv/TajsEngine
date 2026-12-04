#include <iostream>

#include "engine/platform/png.h"
#include "editor/editor.h"
#include "engine/renderer/frame/renderer.h"

#include <stdexcept>
#include <format>
#include <string_view>

namespace {
using tajs::graphics::Device;
using namespace tajs::renderer;

struct Options {
    std::filesystem::path scene;
    std::filesystem::path capture_directory;
    bool warp = false;
    bool validation = false;
    bool ambient_occlusion = true;
    bool screen_reflections = false;
    bool timings = false;
    bool help = false;
};

Options parse_options(int argc, wchar_t **argv) {
    Options options;
    for (int index = 1; index < argc; ++index) {
        const std::wstring_view flag(argv[index]);
        if (flag == L"--scene" || flag == L"--capture-dir") {
            if (++index == argc || std::wstring_view(argv[index]).starts_with(L"--")) {
                throw std::runtime_error("Expected a path after --scene or --capture-dir.");
            }
            (flag == L"--scene" ? options.scene : options.capture_directory) = argv[index];
        } else if (flag == L"--warp") {
            options.warp = true;
        } else if (flag == L"--validate") {
            options.validation = true;
        } else if (flag == L"--no-ao") {
            options.ambient_occlusion = false;
        } else if (flag == L"--reflections") {
            options.screen_reflections = true;
        } else if (flag == L"--timings") {
            options.timings = true;
        } else if (flag == L"--help") {
            options.help = true;
        } else {
            throw std::runtime_error("Unknown argument. Run TajsEngine --help.");
        }
    }
    return options;
}

std::filesystem::path assets_directory() {
    std::wstring executable(32'768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (length == 0 || length >= executable.size()) {
        throw std::runtime_error("Could not locate the viewer assets.");
    }
    executable.resize(length);
    return std::filesystem::path(executable).parent_path() / L"assets";
}

void capture_batch(const Options &options, const std::filesystem::path &assets) {
    constexpr unsigned width = 1280;
    constexpr unsigned height = 720;
    Device graphics(nullptr, options.warp, options.validation);
    Renderer renderer(graphics, assets);
    renderer.resize(width, height);
    std::filesystem::create_directories(options.capture_directory);
    std::vector<std::filesystem::path> scenes{assets / L"courtyard.scene", assets / L"fixture.scene"};
    if (!options.scene.empty()) {
        scenes = {options.scene};
    }
    for (const auto &path : scenes) {
        const auto scene = tajs::scene::read_scene(path);
        renderer.set_scene(scene, true);
        auto frame = frame_options(scene.render_settings);
        frame.ambient_occlusion &= options.ambient_occlusion;
        frame.screen_reflections |= options.screen_reflections;
        for (unsigned technique = 0; technique < techniques.size(); ++technique) {
            for (unsigned index = 0; index < outputs.size(); ++index) {
                frame.technique = static_cast<Technique>(technique);
                frame.output = static_cast<Output>(index);
                renderer.draw(scene.camera, frame);
                const auto filename = path.stem().wstring() + L"-" + techniques[technique].file_stem + L"-" +
                                      outputs[index].file_stem + L".png";
                tajs::platform::write_png(options.capture_directory / filename, width, height, renderer.capture());
                std::wcout << filename;
                if (options.timings) {
                    const auto &[shadow, surfaces, visibility, occlusion, lighting, reflections, materials, preview] = renderer.timings().milliseconds;
                    std::wcout << std::format(L" | GPU ms: shadow {:.3f}, surfaces {:.3f}, visibility {:.3f}, AO {:.3f}, "
                                              L"lighting {:.3f}, reflections {:.3f}, materials {:.3f}, preview {:.3f}",
                                              shadow, surfaces, visibility, occlusion, lighting, reflections, materials, preview);
                }
                std::wcout << L'\n';
            }
        }
    }
}
} // namespace

int wmain(int argc, wchar_t **argv) {
    bool interactive = false;
    try {
        const auto options = parse_options(argc, argv);
        if (options.help) {
            std::cout << "TajsEngine [--scene FILE] [--capture-dir DIRECTORY] [--warp] [--validate] [--no-ao] [--reflections] [--timings]\n";
            std::cout << "FILE may be a .scene, .gltf or .glb file.\n";
            return 0;
        }
        if (options.capture_directory.empty() && options.screen_reflections) {
            throw std::runtime_error("--reflections is for offscreen captures. Use Render settings in the editor.");
        }
        const auto assets = assets_directory();
        interactive = options.capture_directory.empty();
        if (interactive) {
            DWORD console_processes[2]{};
            if (GetConsoleProcessList(console_processes, 2) == 1) {
                ShowWindow(GetConsoleWindow(), SW_HIDE);
            }
            tajs::editor::run(assets, options.scene, options.warp, options.validation, options.ambient_occlusion);
        } else {
            capture_batch(options, assets);
        }
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "TajsEngine: " << error.what() << '\n';
        if (interactive) {
            MessageBoxA(nullptr, error.what(), "TajsEngine", MB_OK | MB_ICONERROR);
        }
        return 1;
    }
}
