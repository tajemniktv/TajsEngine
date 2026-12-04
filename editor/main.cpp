#include <iostream>

#include "engine/platform/png.h"
#include "engine/platform/window.h"
#include "engine/renderer/frame/renderer.h"

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <string_view>

namespace {
using tajs::graphics::Device;
using tajs::platform::Window;
using namespace tajs::renderer;

enum Command : unsigned {
    Courtyard = 100, Fixture, Open, SaveCapture, Exit, SaveCamera, RestoreCamera, ResetCamera,
    Hard = 200, Filtered,
    ShadowMap = 300, Visibility, Lighting
};

struct Options {
    std::filesystem::path scene;
    std::filesystem::path capture_directory;
    bool warp = false;
    bool validation = false;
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

HMENU make_menu() {
    const HMENU menu = CreateMenu();
    const HMENU scene = CreatePopupMenu();
    const HMENU technique = CreatePopupMenu();
    const HMENU inspector = CreatePopupMenu();
    const HMENU camera = CreatePopupMenu();
    AppendMenuW(scene, MF_STRING, Courtyard, L"&Courtyard");
    AppendMenuW(scene, MF_STRING, Fixture, L"Shadow &fixture");
    AppendMenuW(scene, MF_STRING, Open, L"&Open scene...");
    AppendMenuW(scene, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(scene, MF_STRING, SaveCapture, L"Save &PNG...\tF12");
    AppendMenuW(scene, MF_STRING, Exit, L"E&xit");
    for (unsigned index = 0; index < techniques.size(); ++index) {
        const std::wstring label = std::wstring(techniques[index].label) + L"\t" + std::to_wstring(index + 1);
        AppendMenuW(technique, MF_STRING, Hard + index, label.c_str());
    }
    for (unsigned index = 0; index < outputs.size(); ++index) {
        const std::wstring label = std::wstring(outputs[index].label) + L"\t" + std::to_wstring(index + 3);
        AppendMenuW(inspector, MF_STRING, ShadowMap + index, label.c_str());
    }
    AppendMenuW(camera, MF_STRING, SaveCamera, L"&Bookmark current view\tF5");
    AppendMenuW(camera, MF_STRING, RestoreCamera, L"&Return to bookmark\tHome");
    AppendMenuW(camera, MF_STRING, ResetCamera, L"&Reset to scene camera\tEnd");
    AppendMenuW(camera, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(camera, MF_GRAYED, 0, L"Right-drag to look");
    AppendMenuW(camera, MF_GRAYED, 0, L"WASD to fly, Q/E to descend or ascend");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(scene), L"&Scene");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(technique), L"&Technique");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(inspector), L"&Inspect");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(camera), L"&Camera");
    return menu;
}

unsigned keyboard_command(Window &window) {
    constexpr std::pair<unsigned, Command> bindings[] = {
        {'1', Hard}, {'2', Filtered}, {'3', ShadowMap}, {'4', Visibility}, {'5', Lighting},
        {VK_F5, SaveCamera}, {VK_HOME, RestoreCamera}, {VK_END, ResetCamera}, {VK_F12, SaveCapture}
    };
    for (const auto &[key, command] : bindings) {
        if (window.take_key(key)) {
            return command;
        }
    }
    return 0;
}

bool update_camera(Window &window, Camera &camera, float seconds) {
    const POINT mouse = window.take_mouse_delta();
    const float forward = static_cast<float>(window.down('W') - window.down('S'));
    const float right = static_cast<float>(window.down('D') - window.down('A'));
    const float up = static_cast<float>(window.down('E') - window.down('Q'));
    if (mouse.x == 0 && mouse.y == 0 && forward == 0 && right == 0 && up == 0) {
        return false;
    }
    const float pace = (window.down(VK_SHIFT) ? 12.0f : 4.0f) * seconds;
    camera.turn(static_cast<float>(mouse.x) * 0.0035f, static_cast<float>(-mouse.y) * 0.0035f);
    camera.move(forward * pace, right * pace, up * pace);
    return true;
}

void run_viewer(const Options &options, const std::filesystem::path &assets) {
    Window window(make_menu());
    Device graphics(window.handle(), options.warp, options.validation);
    Renderer renderer(graphics, assets);

    std::wstring scene_name;
    Camera scene_camera;
    Camera camera;
    Camera bookmark;
    auto open_scene = [&](const std::filesystem::path &path) {
        const auto scene = load_scene(path);
        renderer.set_scene(scene);
        scene_name = path.stem();
        scene_camera = camera = bookmark = scene.camera;
    };
    open_scene(options.scene.empty() ? assets / L"courtyard.scene" : options.scene);

    auto technique = Technique::Hard;
    auto output = Output::Lighting;
    auto last_tick = std::chrono::steady_clock::now();
    bool redraw = true;
    while (window.poll()) {
        const auto now = std::chrono::steady_clock::now();
        const float seconds = std::min(0.05f, std::chrono::duration<float>(now - last_tick).count());
        last_tick = now;
        const auto menu_command = window.take_command();
        const auto key_command = keyboard_command(window);
        const auto command = menu_command ? menu_command : key_command;
        std::filesystem::path capture;
        try {
            switch (command) {
                case Exit: return;
                case Courtyard: open_scene(assets / L"courtyard.scene"); break;
                case Fixture: open_scene(assets / L"fixture.scene"); break;
                case Open:
                    if (auto path = window.select_scene(); !path.empty()) {
                        open_scene(path);
                    }
                    break;
                case Hard: technique = Technique::Hard; break;
                case Filtered: technique = Technique::Filtered; break;
                case ShadowMap: output = Output::ShadowMap; break;
                case Visibility: output = Output::Visibility; break;
                case Lighting: output = Output::Lighting; break;
                case SaveCamera: bookmark = camera; break;
                case RestoreCamera: camera = bookmark; break;
                case ResetCamera: camera = scene_camera; break;
                case SaveCapture:
                    capture = window.select_capture(scene_name + L"-" + techniques[static_cast<unsigned>(technique)].file_stem + L"-" +
                        outputs[static_cast<unsigned>(output)].file_stem + L".png");
                    break;
            }
        } catch (const std::exception &error) {
            MessageBoxA(window.handle(), error.what(), "TajsEngine", MB_OK | MB_ICONERROR);
        }
        const SIZE size = window.client_size();
        const bool paint = window.take_redraw();
        const bool moving = update_camera(window, camera, seconds);
        redraw = redraw || command || paint || moving;
        if (size.cx <= 0 || size.cy <= 0 || !redraw) {
            WaitMessage();
            continue;
        }
        if (command || paint) {
            const auto index = static_cast<unsigned>(output);
            CheckMenuRadioItem(GetSubMenu(GetMenu(window.handle()), 1), Hard, Filtered,
                               technique == Technique::Hard ? Hard : Filtered, MF_BYCOMMAND);
            CheckMenuRadioItem(GetSubMenu(GetMenu(window.handle()), 2), ShadowMap, Lighting,
                               ShadowMap + index, MF_BYCOMMAND);
            window.title(L"TajsEngine | " + scene_name + L" | " + techniques[static_cast<unsigned>(technique)].label +
                         L" | " + outputs[index].label);
        }
        const auto width = static_cast<unsigned>(size.cx);
        const auto height = static_cast<unsigned>(size.cy);
        renderer.resize(width, height);
        renderer.draw(camera, technique, output);
        if (!capture.empty()) {
            try {
                tajs::platform::write_png(capture, width, height, renderer.capture());
            } catch (const std::exception &error) {
                MessageBoxA(window.handle(), error.what(), "TajsEngine PNG export", MB_OK | MB_ICONERROR);
            }
        }
        redraw = false;
    }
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
        const auto scene = load_scene(path);
        renderer.set_scene(scene);
        for (unsigned technique = 0; technique < techniques.size(); ++technique) {
            for (unsigned index = 0; index < outputs.size(); ++index) {
                renderer.draw(scene.camera, static_cast<Technique>(technique), static_cast<Output>(index));
                const auto filename = path.stem().wstring() + L"-" + techniques[technique].file_stem + L"-" +
                                      outputs[index].file_stem + L".png";
                tajs::platform::write_png(options.capture_directory / filename, width, height, renderer.capture());
                std::wcout << filename << L'\n';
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
            std::cout << "TajsEngine [--scene FILE] [--capture-dir DIRECTORY] [--warp] [--validate]\n";
            return 0;
        }
        const auto assets = assets_directory();
        interactive = options.capture_directory.empty();
        if (interactive) {
            run_viewer(options, assets);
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
