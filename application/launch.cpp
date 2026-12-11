#include "application/commands.h"
#include "application/diagnostics.h"
#include "application/options.h"
#include "application/profiling.h"
#include "application/project_launcher.h"

#include "editor/editor.h"
#include "editor/render_preferences.h"
#include "engine/assets/derived_data_preferences.h"
#include "engine/core/log.h"
#include "engine/platform/atomic_file.h"
#include "engine/platform/diagnostics/clock.h"
#include "engine/platform/diagnostics/failure_bundle.h"

#include <chrono>
#include <format>
#include <iostream>
#include <stdexcept>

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

void hide_private_console() {
    DWORD console_processes[2]{};
    if (GetConsoleProcessList(console_processes, 2) == 1) {
        ShowWindow(GetConsoleWindow(), SW_HIDE);
    }
}
} // namespace

std::filesystem::path executable_path() {
    std::wstring executable(32'768, L'\0');
    DWORD const  length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (length == 0 || length >= executable.size()) {
        throw std::runtime_error("Could not locate the running TajsEngine executable.");
    }
    executable.resize(length);
    return std::filesystem::path(executable);
}

std::filesystem::path runtime_assets() { return executable_path().parent_path() / L"assets"; }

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
             options.validate_project || !options.native_project.empty() || !options.save_level.empty() || !options.edits.empty())) {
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
        if (capture.path_samples != 0 && (capture.technique || capture.output)) {
            throw std::runtime_error("--path-samples selects its own reference technique and output.");
        }
        if (capture.path_bounces && capture.path_samples == 0U) {
            throw std::runtime_error("--path-bounces requires --path-samples.");
        }
        if (capture.capture_directory.empty() && capture_options) {
            throw std::runtime_error("Capture options require --capture-dir.");
        }
        std::optional<EditorStartupWindow> startup;
        if (argc == 1) {
            interactive = true;
            hide_private_console();
            core::log(core::LogLevel::Info, "launcher", "Waiting for project selection");
            options.capture.input = select_project();
            if (capture.input.empty())
                return 0;
            core::log_path(core::LogLevel::Info, "launcher", "Selected project", capture.input);
            startup.emplace();
        }
        static_cast<void>(platform::diagnostics::install_native_clock());
        tracy.emplace();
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
                assets, capture.input, capture.warp, capture.validation, capture.ambient_occlusion, options.ui_script,
                [&capture] { launch_ui_gallery(capture.warp, capture.validation); },
                startup ? editor::StartupProgress{[&startup](wchar_t const* stage) {
                    if (stage)
                        startup->show_stage(stage);
                    else
                        startup->close();
                }}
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
        core::log(core::LogLevel::Error, "host", error.what());
        if (runtime_started && tajs::diagnostics::recorder().enabled()) {
            try {
                auto const failure = tajs::editor::editor_preferences_path().parent_path() / L"failures" /
                                     std::format(L"failure-{}-{}", GetCurrentProcessId(), tajs::diagnostics::next_id());
                static_cast<void>(tajs::platform::diagnostics::write_failure_bundle(failure, error.what()));
            } catch (...) {
            }
        }
        std::cerr << "TajsEngine: " << error.what() << '\n';
        if (interactive && !scripted) {
            MessageBoxA(nullptr, error.what(), "TajsEngine", MB_OK | MB_ICONERROR);
        }
        return 1;
    }
}

} // namespace tajs::application
