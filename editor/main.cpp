#include <iostream>

#include "editor/editor.h"
#include "editor/render_preferences.h"
#include "engine/core/log.h"
#include "engine/platform/png.h"
#include "engine/renderer/frame/renderer.h"

#include <chrono>
#include <stdexcept>
#include <format>
#include <string_view>
#include <cwchar>
#include <optional>
#include <algorithm>
#include <vector>

namespace {
namespace core = tajs::core;
using tajs::graphics::Device;
using namespace tajs::renderer;

void open_application_log(bool validation) noexcept {
    try {
        const auto time = std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now());
        const auto name = std::format(L"TajsEngine-{:%Y%m%dT%H%M%S}Z-{}.log", time, GetCurrentProcessId());
        const auto destination = tajs::editor::editor_preferences_path().parent_path() / L"logs" / name;
        core::open_log(destination, validation ? core::LogLevel::Debug : core::LogLevel::Info);
    } catch (...) {
        // The editor and command line remain usable without a writable log.
    }
}

struct Options {
    std::filesystem::path scene;
    std::filesystem::path capture_directory;
    bool warp = false;
    bool validation = false;
    bool ambient_occlusion = true;
    bool screen_reflections = false;
    bool gpu_frustum_culling = true;
    bool timings = false;
    bool linear_capture = false;
    unsigned path_samples = 0;
    unsigned width = 1280;
    unsigned height = 720;
    std::optional<Output> output;
    std::optional<Technique> technique;
    bool help = false;
};

unsigned positive_number(std::wstring_view value, unsigned maximum, const char *name) {
    if (value.empty() || value.find_first_not_of(L"0123456789") != std::wstring_view::npos) {
        throw std::runtime_error(std::format("{} must be a positive integer.", name));
    }
    const std::wstring number(value);
    const auto result = std::wcstoul(number.c_str(), nullptr, 10);
    if (result == 0 || result > maximum) {
        throw std::runtime_error(std::format("{} must be between 1 and {}.", name, maximum));
    }
    return static_cast<unsigned>(result);
}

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
        } else if (flag == L"--no-gpu-culling") {
            options.gpu_frustum_culling = false;
        } else if (flag == L"--reflections") {
            options.screen_reflections = true;
        } else if (flag == L"--linear") {
            options.linear_capture = true;
        } else if (flag == L"--path-samples" || flag == L"--size" ||
                   flag == L"--output" || flag == L"--technique") {
            if (++index == argc) {
                throw std::runtime_error("Expected a value after a capture option.");
            }
            const std::wstring_view value(argv[index]);
            if (flag == L"--path-samples") {
                options.path_samples = positive_number(value, tajs::scene::RenderSettings::max_reference_samples,
                                                       "Path sample count");
            } else if (flag == L"--size") {
                const auto separator = value.find(L'x');
                if (separator == std::wstring_view::npos) {
                    throw std::runtime_error("Capture size must use WIDTHxHEIGHT.");
                }
                const auto limit = D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;
                options.width = positive_number(value.substr(0, separator), limit, "Width");
                options.height = positive_number(value.substr(separator + 1), limit, "Height");
            } else if (flag == L"--output") {
                const auto output = std::ranges::find_if(outputs, [&](const auto &item) { return value == item.file_stem; });
                if (output == outputs.end() || output->stage == Stage::Reference) {
                    throw std::runtime_error("Unknown raster output. Use --path-samples for the path reference.");
                }
                options.output = static_cast<Output>(output - outputs.begin());
            } else {
                const auto technique = std::ranges::find_if(techniques, [&](const auto &item) { return value == item.file_stem; });
                if (technique == techniques.end()) {
                    throw std::runtime_error("Expected hard, filtered, soft, or ray after --technique.");
                }
                options.technique = static_cast<Technique>(technique - techniques.begin());
            }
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
    const auto width = options.width;
    const auto height = options.height;
    Device graphics(nullptr, options.warp, options.validation);
    Renderer renderer(graphics, assets);
    renderer.resize(width, height);
    std::filesystem::create_directories(options.capture_directory);
    const auto scenes = options.scene.empty() ? tajs::scene::read_project(assets / L"lab.tajsproject").scenes :
                                               std::vector{options.scene};
    for (const auto &path : scenes) {
        const auto scene = tajs::scene::read_scene(path);
        auto base = frame_options(scene.render_settings);
        base.ambient_occlusion &= options.ambient_occlusion;
        base.screen_reflections |= options.screen_reflections;
        base.gpu_frustum_culling &= options.gpu_frustum_culling;
        std::vector<FrameOptions> frames;
        if (options.path_samples != 0) {
            base.output = Output::PathReference;
            base.reference_samples = options.path_samples;
            frames.push_back(base);
        } else {
            for (unsigned technique = 0; technique < techniques.size(); ++technique) {
                if (options.technique && *options.technique != static_cast<Technique>(technique)) {
                    continue;
                }
                for (unsigned index = 0; index < outputs.size(); ++index) {
                    const auto output = static_cast<Output>(index);
                    if (output == Output::PathReference || (options.output && *options.output != output)) {
                        continue;
                    }
                    auto &frame = frames.emplace_back(base);
                    frame.technique = static_cast<Technique>(technique);
                    frame.output = output;
                }
            }
        }
        const auto uploads = renderer.set_scene(scene, std::ranges::any_of(frames, frame_needs_ray_scene));
        renderer.reset_surface_history();
        if (options.timings) {
            std::wcout << path.filename().wstring() << L" | " << uploads.meshes_in_use << L" resident meshes, "
                       << scene.objects.size() << L" entities";
            if (const auto budget = graphics.video_memory_budget()) {
                constexpr double mib = 1024.0 * 1024.0;
                std::wcout << std::format(L", local memory {:.1f}/{:.1f} MiB", static_cast<double>(budget->usage_bytes) / mib,
                                          static_cast<double>(budget->budget_bytes) / mib);
            }
            std::wcout << L'\n';
            const auto staging = graphics.upload_staging_stats();
            constexpr double mib = 1024.0 * 1024.0;
            std::wcout << std::format(L"Upload staging | {:.1f} MiB copied, {:.1f} MiB reusable, "
                                      L"{} arena allocations, {} reuses, {} transient allocations, {} retired resources pending\n",
                                      static_cast<double>(staging.staged_bytes) / mib,
                                      static_cast<double>(staging.reusable_capacity_bytes) / mib,
                                      staging.reusable_allocations, staging.reuses, staging.transient_allocations,
                                      staging.deferred_resources);
        }
        if (options.path_samples != 0) {
            const auto &frame = frames.front();
            for (unsigned sample = 0; sample < options.path_samples; ++sample) {
                renderer.draw(scene.camera, frame);
            }
            if (!renderer.frame_plan().available()) {
                throw std::runtime_error("The path reference requires a published ray scene.");
            }
            const auto name = path.stem().wstring() + L"-path-reference";
            tajs::platform::write_png(options.capture_directory / (name + L".png"), width, height, renderer.capture());
            tajs::platform::write_pfm(options.capture_directory / (name + L".pfm"), renderer.capture_linear(frame.output));
            std::wcout << name << L" | " << renderer.path_samples() << L" samples/pixel\n";
            continue;
        }
        for (const auto &frame : frames) {
            const auto technique = static_cast<unsigned>(frame.technique);
            const auto index = static_cast<unsigned>(frame.output);
            renderer.draw(scene.camera, frame);
            if (!renderer.frame_plan().available()) {
                throw std::runtime_error("The selected output requires a published ray scene.");
            }
            while (frame.output == Output::Lighting && frame.temporal_antialiasing && renderer.temporal_pending()) {
                renderer.draw(scene.camera, frame);
            }
            const auto filename = path.stem().wstring() + L"-" + techniques[technique].file_stem + L"-" +
                                  outputs[index].file_stem + L".png";
            tajs::platform::write_png(options.capture_directory / filename, width, height, renderer.capture());
            if (options.linear_capture && frame.output == Output::Lighting) {
                auto linear_filename = std::filesystem::path(filename).replace_extension(L".pfm");
                tajs::platform::write_pfm(options.capture_directory / linear_filename, renderer.capture_linear());
            }
            std::wcout << filename;
            if (options.timings) {
                const auto &[culling, shadow, surfaces, visibility, occlusion, probes, lighting, reflections, materials, reference, reconstruction, preview] = renderer.timings().milliseconds;
                std::wcout << std::format(L" | GPU ms: culling {:.3f}, shadow {:.3f}, surfaces {:.3f}, visibility {:.3f}, AO {:.3f}, probes {:.3f}, "
                                          L"lighting {:.3f}, reflections {:.3f}, materials {:.3f}, reference {:.3f}, temporal {:.3f}, preview {:.3f}",
                                          culling, shadow, surfaces, visibility, occlusion, probes, lighting, reflections, materials, reference, reconstruction, preview);
            }
            std::wcout << L'\n';
        }
    }
}
} // namespace

int wmain(int argc, wchar_t **argv) {
    bool interactive = false;
    bool logging_attempted = false;
    try {
        const auto options = parse_options(argc, argv);
        if (options.help) {
            std::cout << "TajsEngine [--scene FILE] [--capture-dir DIRECTORY] [--warp] [--validate] [--no-ao] [--no-gpu-culling] [--reflections] [--timings] [--linear] [--path-samples COUNT] [--size WIDTHxHEIGHT] [--technique NAME] [--output NAME]\n";
            std::cout << "FILE may be a .tajsproject, .scene, .gltf or .glb file.\n";
            return 0;
        }
        open_application_log(options.validation);
        logging_attempted = true;
        if (options.capture_directory.empty() && !options.gpu_frustum_culling) {
            throw std::runtime_error("--no-gpu-culling is for offscreen captures. Use Scene settings in the editor.");
        }
        if (options.capture_directory.empty() && options.screen_reflections) {
            throw std::runtime_error("--reflections is for offscreen captures. Use Render settings in the editor.");
        }
        if (options.path_samples != 0 && (options.technique || options.output)) {
            throw std::runtime_error("--path-samples selects its own reference technique and output.");
        }
        if (options.capture_directory.empty() && (options.linear_capture || options.path_samples != 0 ||
            options.technique || options.output || options.width != 1280 || options.height != 720)) {
            throw std::runtime_error("Capture options require --capture-dir.");
        }
        const auto assets = assets_directory();
        interactive = options.capture_directory.empty();
        if (interactive) {
            core::enable_log_history();
        }
        core::log(core::LogLevel::Info, "host", interactive ? "Starting native editor" : "Starting offscreen capture");
        core::log_path(core::LogLevel::Debug, "host", "Runtime asset directory", assets);
        if (interactive) {
            DWORD console_processes[2]{};
            if (GetConsoleProcessList(console_processes, 2) == 1) {
                ShowWindow(GetConsoleWindow(), SW_HIDE);
            }
            tajs::editor::run(assets, options.scene, options.warp, options.validation, options.ambient_occlusion);
        } else {
            capture_batch(options, assets);
            core::log_path(core::LogLevel::Info, "host", "Capture batch finished", options.capture_directory);
        }
        core::log(core::LogLevel::Info, "host", "Session finished");
        return 0;
    } catch (const std::exception &error) {
        if (!logging_attempted) {
            open_application_log(false);
        }
        core::log(core::LogLevel::Error, "host", error.what());
        std::cerr << "TajsEngine: " << error.what() << '\n';
        if (interactive) {
            MessageBoxA(nullptr, error.what(), "TajsEngine", MB_OK | MB_ICONERROR);
        }
        return 1;
    }
}
