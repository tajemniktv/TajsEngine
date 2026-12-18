#include "application/diagnostics.h"
#include "application/options.h"

#include "editor/diagnostics/diagnostics.h"
#include "editor/scene_tools.h"
#include "engine/core/diagnostics/session.h"
#include "engine/core/document_json.h"
#include "engine/graphics/diagnostics/capability_report.h"
#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/diagnostics/gpu_counters.h"
#include "engine/graphics/diagnostics/vendor_telemetry.h"
#include "engine/project/project_identity.h"
#include "engine/platform/diagnostics/clock.h"
#include "engine/project/native_project.h"
#include "tajs_build_identity.h"

#include <format>
#include <iostream>
#include <stdexcept>

namespace tajs::application {
namespace {
void write_diagnostics_settings_list(std::filesystem::path const& source) {
    namespace scene = tajs::scene;
    auto const descriptor = scene::is_native_project(source) ? std::optional(source) : scene::find_native_project(source);
    if (!descriptor)
        throw std::runtime_error("List diagnostics settings with --open FILE in a native project.");
    auto const settings = scene::NativeProject::read_descriptor(*descriptor).render_settings.diagnostics;
    std::cout << "setting\tvalue\tdefault\tmodified\trestart_required\n" << std::boolalpha;
    for (auto const& definition : scene::diagnostics_setting_schema()) {
        auto const value = definition.get(settings);
        std::cout << definition.key << '\t' << core::format_setting_value(value) << '\t'
                  << core::format_setting_value(definition.default_value) << '\t' << (value != definition.default_value) << '\t'
                  << definition.restart_required << '\n';
    }
}
tajs::scene::ProjectRenderSettings startup_diagnostics_policy(Options const& options) {
    TAJS_PROFILE_SCOPE_CATEGORY("Project diagnostics bootstrap", tajs::diagnostics::Category::Startup);
    auto source = options.capture.input;
    if (source.empty())
        source = options.native_project;
    std::optional<std::filesystem::path> project;
    if (tajs::scene::is_native_project(source))
        project = source;
    else if (tajs::scene::is_native_scene(source))
        project = tajs::scene::find_native_project(source);
    auto settings = project ? tajs::scene::NativeProject::read_descriptor(*project).render_settings : tajs::scene::ProjectRenderSettings{};
    tajs::editor::apply_diagnostics_policy(settings.diagnostics);
    return settings;
}

tajs::diagnostics::CaptureManifest diagnostics_session_manifest(Options const& options, tajs::scene::ProjectRenderSettings const& settings,
                                                                std::filesystem::path const& shaders) {
    using namespace tajs;
    diagnostics::CaptureManifest manifest;
    manifest.session_name = options.capture.capture_directory.empty() ? "Editor startup" : "Offscreen capture";
    auto text = [](std::filesystem::path const& path) { return editor::utf8(path.wstring()); };
    auto source = options.capture.input;
    if (!source.empty())
        source = std::filesystem::absolute(source).lexically_normal();
    manifest.workload["scene"] = source.empty() ? "unsaved" : text(source);
    manifest.workload["cache_state"] = "unknown";
    manifest.workload["phase"] = options.capture.capture_directory.empty() ? "interactive_startup" : "offscreen_capture";
    for (auto const& [key, value] : options.diagnostics_context) {
        manifest.workload[key] = value;
        manifest.instrumentation["declared_context." + key] = "explicit command line declaration";
    }
    manifest.metadata["project_render_settings_at_launch"] = scene::encode_render_settings(settings.values);
    manifest.metadata["shader_directory"] = text(shaders);
    std::wstring executable(32768, L'\0');
    auto const   length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (length != 0 && length < executable.size()) {
        executable.resize(length);
        manifest.metadata["executable_path"] = editor::utf8(executable);
    }
    auto const project = scene::is_native_project(source) ? std::optional(source)
                         : scene::is_native_scene(source) ? scene::find_native_project(source)
                                                          : std::nullopt;
    if (project)
        manifest.metadata["project_directory"] = text(project->parent_path());
    manifest.instrumentation["diagnostics_settings"] = scene::encode_diagnostics_settings(settings.diagnostics);
    manifest.instrumentation["validation_cli"] = options.capture.validation ? "gpu" : "default";
    manifest.instrumentation["display_observations"] = "not_recorded";
    manifest.metadata["capture_width"] = std::to_string(options.capture.width);
    manifest.metadata["capture_height"] = std::to_string(options.capture.height);
    manifest.metadata["capture_path_samples"] = std::to_string(options.capture.path_samples);
    manifest.metadata["capture_path_bounces"] = options.capture.path_bounces ? std::to_string(*options.capture.path_bounces) : "project";
    manifest.metadata["capture_ao"] = options.capture.ambient_occlusion ? "project" : "disabled";
    manifest.metadata["capture_frustum_culling"] = options.capture.gpu_frustum_culling ? "project" : "disabled";
    manifest.metadata["capture_reflections"] = options.capture.screen_reflections ? "enabled" : "project";
    manifest.metadata["capture_output"] = options.capture.output         ? std::to_string(static_cast<unsigned>(*options.capture.output))
                                          : options.capture.path_samples ? "path_reference"
                                                                         : "all_non_reference";
    manifest.metadata["capture_technique"] =
        options.capture.technique ? std::to_string(static_cast<unsigned>(*options.capture.technique)) : "all";
    if (!options.capture.report_path.empty())
        manifest.artifacts.push_back(text(std::filesystem::absolute(options.capture.report_path)));
#if defined(TAJS_SOURCE_REVISION)
    manifest.metadata["source_revision"] = TAJS_SOURCE_REVISION;
#endif
#if defined(TAJS_SOURCE_DIRTY)
    manifest.metadata["source_dirty"] = TAJS_SOURCE_DIRTY;
#endif
#if defined(TAJS_BUILD_CONFIGURATION)
    manifest.metadata["build_configuration"] = TAJS_BUILD_CONFIGURATION;
#endif
    return manifest;
}
} // namespace

void DiagnosticsSession::begin(Options const& options, std::filesystem::path const& shaders) {
    auto const settings = startup_diagnostics_policy(options);
    if (options.diagnostics_session.empty())
        return;
    using namespace tajs;
    diagnostics::SessionRequest request{
        .directory = std::filesystem::absolute(options.diagnostics_session),
        .manifest = diagnostics_session_manifest(options, settings, shaders),
        .duration_ms = options.diagnostics_duration_ms,
        .include_pre_trigger = true,
        .enrich_manifest = tajs::project::enrich_manifest,
        .finalize_manifest = [](diagnostics::CaptureManifest& manifest, diagnostics::CaptureWindow const& window) {
            editor::finalize_render_manifest(manifest, window);
        }};
    std::string error;
    if (!diagnostics::sessions().start(std::move(request), &error))
        throw std::runtime_error("Diagnostics session: " + error);
    started_ = true;
}

void DiagnosticsSession::finish() {
    if (!started_)
        return;
    diagnostics::sessions().stop();
    diagnostics::sessions().wait();
    started_ = false;
    auto const progress = diagnostics::sessions().progress();
    if (progress.state == diagnostics::SessionState::Failed)
        throw std::runtime_error("Diagnostics export: " + progress.error);
}

DiagnosticsSession::~DiagnosticsSession() {
    try {
        finish();
    } catch (...) {
    }
}

std::optional<int> run_diagnostics_command(Options const& options, int argc) {
    if (options.diagnostics_info) {
        if (argc != 2)
            throw std::runtime_error("--diagnostics-info is standalone and does not create a graphics device.");
        static_cast<void>(tajs::platform::diagnostics::install_native_clock());
        auto const                clock = tajs::diagnostics::clock_provider();
        tajs::document_json::Json info{
            {"schema_version", 1},
            {"kind", "diagnostics_backend_info"},
            {"native_recorder", {{"status", "available"}}},
            {"clock", {{"name", clock.name}, {"domain", clock.domain}, {"frequency_hz", clock.frequency}}},
            {"tracy", {{"compiled", tajs::diagnostics::tracy_compiled()}, {"connected", tajs::diagnostics::tracy_connected()}}},
            {"pix_markers", {{"compiled", tajs::graphics::pix_markers_compiled()}, {"effective_status", "unqueried"}}},
            {"adlx", {{"compiled", tajs::graphics::AdlxTelemetry::compiled()}, {"effective_status", "unqueried"}}},
            {"gpa", {{"compiled", tajs::graphics::GpuCounters::compiled()}, {"effective_status", "unqueried"}}},
            {"graphics_device", {{"created", false}, {"capability_status", "unqueried"}}},
            {"display_observations", {{"status", "not_recorded"}, {"provider", "external PresentMon workflow"}}}};
        std::cout << info.dump(2) << '\n';
        return 0;
    }
    if (!options.diagnostics_ags_library.empty()) {
        if (argc != 3 || !options.diagnostics_ags_library.is_absolute())
            throw std::runtime_error("Use --diagnostics-ags-info ABSOLUTE_DLL_PATH as a standalone explicit query.");
        auto const info = tajs::graphics::query_ags_info(options.diagnostics_ags_library);
        std::cout << tajs::graphics::vendor_status_name(info.status) << ": " << info.reason << '\n'
                  << "Driver: " << info.driver_version << "\nSoftware: " << info.software_version << '\n';
        for (auto const& device : info.devices) {
            std::cout << std::format("{} vendor=0x{:04x} device=0x{:04x} compute_units={} work_groups={} local_bytes={}\n", device.name,
                                     device.vendor_id, device.device_id, device.compute_units, device.work_groups, device.local_bytes);
        }
        std::cout << "AGS enumeration is not silently matched to the rendering adapter.\n";
        return info.status == tajs::graphics::VendorStatus::Error ? 1 : 0;
    }
    if (options.diagnostics_compare) {
        if (argc != 4)
            throw std::runtime_error("--diagnostics-compare requires only two saved session paths.");
        auto const comparison = tajs::diagnostics::compare_sessions(tajs::diagnostics::read_session(options.diagnostics_compare->first),
                                                                    tajs::diagnostics::read_session(options.diagnostics_compare->second));
        std::cout << tajs::diagnostics::comparison_json(comparison) << '\n';
        return comparison.comparable ? 0 : 2;
    }
    if ((options.diagnostics_duration_ms != 0 || !options.diagnostics_context.empty()) && options.diagnostics_session.empty()) {
        throw std::runtime_error("Diagnostics duration/context require --diagnostics-session DIRECTORY.");
    }
    if (options.list_diagnostics_settings) {
        if (argc != 4 || options.capture.input.empty())
            throw std::runtime_error("--list-diagnostics-settings requires only --open FILE.tproject or FILE.tscene.");
        write_diagnostics_settings_list(options.capture.input);
        return 0;
    }
    return std::nullopt;
}

int write_graphics_info(Options const& options, int argc, wchar_t** argv) {
    auto const& capture = options.capture;
    for (int index = 1; index < argc; ++index) {
        std::wstring_view const flag(argv[index]);
        if (flag != L"--graphics-info" && flag != L"--validate") {
            throw std::invalid_argument("--graphics-info accepts only --validate.");
        }
    }
    tajs::graphics::Device device(capture.validation);
    auto const&            caps = device.capabilities();
    std::cout << std::format("Agility SDK {}\nShader Model {}.{} (renderer target 6.8)\nResource binding tier {}\n"
                             "Wave operations: {} ({}-{} lanes)\nNative 16-bit arithmetic: {}\n"
                             "Enhanced barriers: {}\nDXR tier: {}\nMesh shader tier: {}\n",
                             TAJS_D3D12_SDK_VERSION, static_cast<unsigned>(caps.shader_model) >> 4U,
                             static_cast<unsigned>(caps.shader_model) & 15U, static_cast<unsigned>(caps.resource_binding),
                             caps.wave_operations, caps.wave_lane_minimum, caps.wave_lane_maximum, caps.native_16bit_operations,
                             caps.enhanced_barriers, static_cast<unsigned>(caps.raytracing), static_cast<unsigned>(caps.mesh_shaders));
    std::cout << std::format("Direct descriptor-heap indexing: {}\nGPU descriptor copies (Tier 4): {}\n"
                             "Pixel barycentrics: {}\n64-bit atomics: {}\nTyped RGBA16 UAV loads: {}\n"
                             "Variable-rate shading tier: {}\nConservative rasterization tier: {}\n"
                             "Tiled resources tier: {}\nSampler feedback tier: {}\n",
                             caps.direct_heap_indexing, caps.gpu_descriptor_copy, caps.barycentrics, caps.int64_atomics,
                             caps.typed_uav_rgba16, static_cast<unsigned>(caps.variable_shading_rate),
                             static_cast<unsigned>(caps.conservative_rasterization), static_cast<unsigned>(caps.tiled_resources),
                             static_cast<unsigned>(caps.sampler_feedback));
    std::cout << graphics::capability_report(
        [&](D3D12_FEATURE feature, void* data, UINT size) { return device.check_feature_support(feature, data, size); });
    return 0;
}

} // namespace tajs::application
