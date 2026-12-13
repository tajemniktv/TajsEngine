#include "application/commands.h"
#include "application/diagnostics.h"
#include "application/options.h"
#include "application/play_window.h"
#include "application/profiling.h"
#include "application/project_launcher.h"

#include "editor/editor.h"
#include "editor/render_preferences.h"
#include "engine/assets/derived_data_preferences.h"
#include "engine/core/log.h"
#include "engine/graphics/diagnostics/device_removed.h"
#include "engine/platform/atomic_file.h"
#include "engine/platform/window.h"
#include "engine/platform/diagnostics/clock.h"
#include "engine/platform/diagnostics/failure_bundle.h"

#include <chrono>
#include <format>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>

namespace tajs::application {
namespace {
void open_application_log(bool const validation) noexcept {
    try {
        auto const time = std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now());
        auto const name = std::format(L"TajsEngine-{:%Y%m%dT%H%M%S}Z-{}.log", time, GetCurrentProcessId());
        auto const destination = tajs::editor::editor_preferences_path().parent_path() / L"logs" / name;
        core::open_log(destination, validation ? core::LogLevel::Debug : core::LogLevel::Info);
    } catch (...) {
        // The editor and command line remain usable without a writable log.
    }
}

void show_failure(std::string const& message) {
    auto const   count = MultiByteToWideChar(CP_UTF8, 0, message.c_str(), -1, nullptr, 0);
    std::wstring text(static_cast<std::size_t>(count), L'\0');
    if (!count || !MultiByteToWideChar(CP_UTF8, 0, message.c_str(), -1, text.data(), count)) {
        text = L"TajsEngine could not display the error details.";
    }
    MessageBoxW(nullptr, text.c_str(), L"TajsEngine", MB_OK | MB_ICONERROR);
}

void hide_private_console() {
    DWORD console_processes[2]{};
    if (GetConsoleProcessList(console_processes, 2) == 1) {
        ShowWindow(GetConsoleWindow(), SW_HIDE);
    }
}
} // namespace

int run_application(int const argc, wchar_t** argv) {
    bool                        interactive = false;
    bool                        scripted = false;
    bool                        logging_attempted = false;
    bool                        runtime_started = false;
    std::optional<TracyRuntime> tracy;
    DiagnosticsSession          diagnostics_session;
    try {
        auto        options = parse_options(argc, argv);
        auto const& capture = options.capture;
        if (options.help) {
            write_usage();
            return 0;
        }
        bool const capture_options = has_capture_options(capture);
        if (options.editor &&
            (capture_options || !capture.capture_directory.empty() || options.graphics_info || options.diagnostics_info ||
             options.diagnostics_compare || !options.diagnostics_ags_library.empty() || options.list_diagnostics_settings ||
             options.list_properties || options.list_setting_schema || options.list_render_settings || options.list_entities ||
             !options.export_glb.empty() || !options.export_caustics.empty() || options.validate_project ||
             !options.native_project.empty() || !options.save_scene.empty() || !options.edits.empty())) {
            throw std::invalid_argument("--editor selects an interactive session. Specify editor options only.");
        }
        if (auto const result = run_diagnostics_command(options, argc))
            return *result;
        if (auto const result = run_project_query(options, argc))
            return *result;
        open_application_log(capture.validation);
        logging_attempted = true;
        if (options.graphics_info)
            return write_graphics_info(options, argc, argv);

        assets::initialize_derived_data_preferences();
        scripted = !options.ui_script.empty();
        if (run_project_command(options))
            return 0;
        if (capture.capture_directory.empty() && !capture.gpu_frustum_culling) {
            throw std::runtime_error("--no-gpu-culling is for offscreen captures. Use Project settings in the editor.");
        }
        if (capture.capture_directory.empty() && capture.screen_reflections) {
            throw std::runtime_error("--reflections is for offscreen captures. Use Project settings in the editor.");
        }
        if (capture.indirect_debug != renderer::IndirectDebug::None &&
            (capture.path_samples || capture.output != renderer::Output::Lighting)) {
            throw std::runtime_error("--indirect-view requires --output lighting and a raster primary view.");
        }
        if (capture.path_samples != 0 && (capture.technique || capture.output)) {
            throw std::runtime_error("--path-samples selects its own reference technique and output.");
        }
        if (capture.path_bounces && capture.path_samples == 0U) {
            throw std::runtime_error("--path-bounces requires --path-samples.");
        }
        if (capture.capture_directory.empty() && capture_options) {
            throw std::runtime_error("Capture options require --capture-dir.");
        }
        std::optional<std::wstring> startup_name;
        if (argc == 1) {
            interactive = true;
            hide_private_console();
            core::log(core::LogLevel::Info, "launcher", "Waiting for project selection");
            auto selection = select_project();
            if (selection.path.empty())
                return 0;
            options.capture.input = std::move(selection.path);
            core::log_path(core::LogLevel::Info, "launcher", "Selected project", capture.input);
            startup_name.emplace(std::move(selection.name));
        }
        static_cast<void>(platform::diagnostics::install_native_clock());
        tracy.emplace();
        std::optional<EditorStartupWindow> startup;
        if (startup_name) {
            startup.emplace(std::move(*startup_name));
        }
        diagnostics::name_thread(capture.capture_directory.empty() ? "Editor main" : "Capture main");
        auto const assets = runtime_assets();
        diagnostics_session.begin(options, assets);
        runtime_started = true;
        interactive = capture.capture_directory.empty();
        if (interactive) {
            core::enable_log_history();
        }
        core::log(core::LogLevel::Info, "host", interactive ? "Starting native editor" : "Starting offscreen capture");
        core::log_path(core::LogLevel::Debug, "host", "Runtime asset directory", assets);
        if (interactive) {
            hide_private_console();
            tajs::editor::run(
                assets, capture.input, capture.validation, capture.ambient_occlusion, options.ui_script,
                [&capture] { launch_ui_gallery(capture.validation); },
                [&assets](runtime::PlayPreview& preview, auto const& resources, platform::Window& owner) {
                    run_play_window(preview, assets, resources, owner.handle());
                },
                startup ? editor::StartupProgress{[&startup](editor::StartupStage stage) { startup->update(stage); }}
                        : editor::StartupProgress{});
        } else {
            auto const report = tajs::capture::capture_batch(capture, assets, &std::wcout);
            if (!capture.report_path.empty()) {
                tajs::platform::write_atomic_file(capture.report_path,
                                                  [&](std::ostream& out) { tajs::capture::write_capture_report(out, report); });
            }
            core::log_path(core::LogLevel::Info, "host", "Capture batch finished", capture.capture_directory);
        }
        core::log(core::LogLevel::Info, "host", "Session finished");
        diagnostics_session.finish();
        return 0;
    } catch (std::exception const& error) {
        if (!logging_attempted) {
            open_application_log(false);
        }
        auto const* removed = dynamic_cast<graphics::DeviceRemovedError const*>(&error);
        // Full DRED output is already in the graphics log. Keep the dialog
        // focused on the primary HRESULT and the last recorded scene work.
        std::string message(removed ? removed->summary() : std::string_view(error.what()));
        if (runtime_started && diagnostics::recorder().enabled()) {
            try {
                auto const failure = editor::editor_preferences_path().parent_path() / L"failures" /
                                     std::format(L"failure-{}-{}", GetCurrentProcessId(), diagnostics::next_id());
                auto const bundle = platform::diagnostics::write_failure_bundle(failure, error.what(), removed != nullptr);
                if (!bundle.scene_context.empty()) {
                    message += "\n" + bundle.scene_context;
                }
                if (!bundle.session_file.empty()) {
                    auto const path = bundle.session_file.u8string();
                    message += "\nLocal report: ";
                    message.append(reinterpret_cast<char const*>(path.data()), path.size());
                }
            } catch (...) {
                // A missing diagnostics directory must not hide the original error.
            }
        }
        core::log(core::LogLevel::Error, "host", message);
        std::cerr << "TajsEngine: " << message << '\n';
        if (interactive && !scripted) {
            show_failure(message);
        }
        return 1;
    }
}

} // namespace tajs::application
