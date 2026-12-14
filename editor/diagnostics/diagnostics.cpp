#include "engine/core/tasks.h"
#include "editor/diagnostics/diagnostics.h"
#include "editor/diagnostics/retained_history.h"

#include "tajs_build_identity.h"
#include "engine/graphics/diagnostics/options.h"
#include "engine/core/document_json.h"
#include "editor/scene_tools.h"
#include "engine/project/project_identity.h"

#include <shellapi.h>

#include <algorithm>
#include <chrono>
#include <format>
#include <numeric>
#include <set>
#include <tuple>

namespace tajs::editor {
namespace {
constexpr char capture_folder_unavailable[] = "Capture folder is unavailable: LOCALAPPDATA must specify an absolute user profile path.";

std::string path_text(std::filesystem::path const& path) {
    auto const text = path.u8string();
    return {text.begin(), text.end()};
}
diagnostics::Tick ticks(unsigned milliseconds) {
    return static_cast<diagnostics::Tick>(static_cast<long double>(milliseconds) * diagnostics::clock_provider().frequency / 1000.L);
}
auto collection_key(scene::DiagnosticsSettings const& value) {
    return std::tuple(value.enabled, value.cpu_scopes, value.sparse_events, value.tracy_cpu, value.observer_cost, value.event_capacity,
                      value.frame_capacity, value.capture_event_limit, value.capture_frame_limit, value.pre_trigger_ms,
                      value.post_trigger_ms, value.spike_threshold_ms);
}
auto collection_key(diagnostics::Settings const& value) {
    return std::tuple(value.enabled, value.cpu_scopes, value.sparse_events, value.tracy_cpu, value.measure_observer_cost,
                      value.event_capacity, value.frame_capacity, value.capture_event_limit, value.capture_frame_limit,
                      value.pre_trigger_ms, value.post_trigger_ms, value.spike_threshold_ms);
}

std::uint32_t sensor_mask(scene::DiagnosticsSettings const& value) {
    return (value.gpu_utilization ? 1U : 0U) | (value.gpu_clocks ? 0x6U : 0U) | (value.gpu_temperature ? 0x18U : 0U) |
           (value.gpu_power ? 0x60U : 0U) | (value.gpu_memory ? 0x100U : 0U);
}
std::vector<DiagnosticsCapture> capture_catalog(std::filesystem::path const& root) {
    if (!root.is_absolute()) {
        throw std::runtime_error(capture_folder_unavailable);
    }
    std::vector<DiagnosticsCapture> captures;
    auto                            append = [&](std::filesystem::path const& directory, bool failure) {
        if (!std::filesystem::exists(directory))
            return;
        for (auto const& entry : std::filesystem::directory_iterator(directory)) {
            if (!entry.is_directory())
                continue;
            bool const authoritative = std::filesystem::is_regular_file(entry.path() / "session.json");
            bool const incomplete = failure || std::filesystem::exists(entry.path() / "incomplete.json") || !authoritative;
            if (authoritative || std::filesystem::exists(entry.path() / "session.json.part") ||
                std::filesystem::exists(entry.path() / "incomplete.json")) {
                auto name = path_text(entry.path().filename());
                if (incomplete)
                    name += failure ? " [failure bundle]" : " [incomplete]";
                captures.push_back({entry.path(), std::move(name), incomplete});
            }
        }
    };
    append(root, false);
    append(root.parent_path() / "failures", true);
    std::ranges::sort(captures, std::greater{}, &DiagnosticsCapture::name);
    return captures;
}

std::map<std::string, std::string, std::less<>> native_adapter_identity(LUID luid) {
    Microsoft::WRL::ComPtr<IDXGIFactory4>           factory;
    Microsoft::WRL::ComPtr<IDXGIAdapter1>           adapter;
    std::map<std::string, std::string, std::less<>> result;
    result["device"] = std::format("{:08x}:{:08x}", static_cast<unsigned>(luid.HighPart), luid.LowPart);
    result["driver"] = "unavailable";
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))) || FAILED(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter)))) {
        return result;
    }
    DXGI_ADAPTER_DESC1 description{};
    if (SUCCEEDED(adapter->GetDesc1(&description))) {
        result["device"] = std::format("{};vendor={:04x};device={:04x};subsystem={:08x};revision={}", utf8(description.Description),
                                       description.VendorId, description.DeviceId, description.SubSysId, description.Revision);
    }
    LARGE_INTEGER version{};
    if (SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &version))) {
        auto const value = static_cast<std::uint64_t>(version.QuadPart);
        result["driver"] =
            std::format("{}.{}.{}.{}", (value >> 48U) & 0xffffU, (value >> 32U) & 0xffffU, (value >> 16U) & 0xffffU, value & 0xffffU);
    }
    return result;
}

std::string frame_settings(renderer::FrameOptions const& frame) {
    using document_json::Json;
    Json settings{{"technique", static_cast<unsigned>(frame.technique)},
                  {"output", static_cast<unsigned>(frame.output)},
                  {"surface_emission", frame.surface_emission},
                  {"direct_diffuse", frame.direct_diffuse},
                  {"direct_specular", frame.direct_specular},
                  {"environment_lighting", frame.environment_lighting},
                  {"visible_background", frame.visible_background},
                  {"transmission", frame.transmission},
                  {"participating_media", frame.participating_media},
                  {"ambient_occlusion", frame.ambient_occlusion},
                  {"ray_ambient_occlusion", frame.ray_ambient_occlusion},
                  {"specular_indirect", scene::specular_indirect_names.at(static_cast<unsigned>(frame.specular_indirect))},
                  {"temporal_antialiasing", frame.temporal_antialiasing},
                  {"exposure_ev", frame.exposure_ev},
                  {"eye_adaptation", frame.eye_adaptation},
                  {"light_half_life_s", frame.light_half_life_s},
                  {"dark_half_life_s", frame.dark_half_life_s},
                  {"low_light_desaturation", frame.low_light_desaturation},
                  {"ao_radius", frame.ao_radius},
                  {"ao_intensity", frame.ao_intensity},
                  {"reflection_range", frame.reflection_range},
                  {"shadow_filter_scale", frame.shadow_filter_scale},
                  {"hybrid_shadow_distance_m", frame.hybrid_shadow_distance_m},
                  {"paged_local_shadows", frame.paged_local_shadows},
                  {"gpu_frustum_culling", frame.gpu_frustum_culling},
                  {"gpu_occlusion_culling", frame.gpu_occlusion_culling},
                  {"gpu_shadow_culling", frame.gpu_shadow_culling},
                  {"wave_culling", frame.wave_culling},
                  {"static_mesh_lod_error_pixels", frame.static_mesh_lod_error_pixels},
                  {"terrain_cell_proxies", frame.terrain_cell_proxies},
                  {"mesh_cluster_culling", frame.mesh_cluster_culling},
                  {"mesh_page_budget_kib", frame.mesh_page_budget_kib},
                  {"visibility_buffer", frame.visibility_buffer},
                  {"reference_samples", frame.reference_samples},
                  {"continuous_reference", frame.continuous_reference},
                  {"reference_bounces", frame.reference_bounces},
                  {"reference_samples_per_frame", frame.reference_samples_per_frame},
                  {"reference_denoise", frame.reference_denoise},
                  {"mesh_light_sampling", frame.mesh_light_sampling},
                  {"spectral_absorption", frame.spectral_absorption},
                  {"direct_light_sampling", scene::direct_light_sampling_names.at(static_cast<unsigned>(frame.direct_light_sampling))},
                  {"diffuse_indirect", scene::diffuse_indirect_names.at(static_cast<unsigned>(frame.diffuse_indirect))},
                  {"ssil_radius", frame.ssil_radius},
                  {"ssil_strength", frame.ssil_strength},
                  {"probe_spacing", frame.probe_spacing},
                  {"probe_radius", frame.probe_radius},
                  {"probe_strength", frame.probe_strength},
                  {"software_primary", frame.software_primary},
                  {"path_transport", frame.path_transport},
                  {"probe_updates_per_frame", frame.probe_updates_per_frame},
                  {"fsr_quality", frame.fsr_quality},
                  {"fsr_sharpness", frame.fsr_sharpness},
                  {"frame_generation", frame.frame_generation},
                  {"path_phase_target_ms", frame.path_phase_target_ms},
                  {"geometry_detail", scene::render_quality_names.at(static_cast<unsigned>(frame.geometry_detail))},
                  {"shadow_updates", scene::render_quality_names.at(static_cast<unsigned>(frame.shadow_updates))},
                  {"indirect_work", scene::render_quality_names.at(static_cast<unsigned>(frame.indirect_work))},
                  {"shadow_update_budget", frame.shadow_update_budget},
                  {"indirect_ray_budget", frame.indirect_ray_budget},
                  {"directional_shadow_pages", frame.directional_shadow_pages},
                  {"descriptor_binding", static_cast<unsigned>(frame.descriptor_binding)},
                  {"ray_geometry_mode", static_cast<unsigned>(frame.ray_geometry_mode)},
                  {"ray_build_method", scene::ray_build_names.at(static_cast<unsigned>(frame.ray_build.build))},
                  {"ray_instance_builder", scene::ray_build_names.at(static_cast<unsigned>(frame.ray_build.instance_build))},
                  {"ray_instance_rebuild_percent", frame.ray_build.instance_rebuild_percent},
                  {"split_ray_triangles", frame.ray_build.split_triangles},
                  {"gpu_binary_bvh", frame.ray_build.gpu_binary},
                  {"ray_traversal", scene::ray_traversal_names.at(static_cast<unsigned>(frame.ray_build.traversal))},
                  {"async_software_blas", frame.ray_build.asynchronous}};
    return settings.dump();
}

std::string camera_text(scene::Camera const& camera) {
    return std::format(
        "position={},{},{};rotation={},{},{};fov={};clip={},{};projection={};aspect={};ortho={},{};reflection={};medium={},{},{},{},{},{},{}",
        camera.position.x, camera.position.y, camera.position.z, camera.yaw, camera.pitch, camera.roll, camera.vertical_fov_degrees,
        camera.near_distance_m, camera.far_distance_m, static_cast<unsigned>(camera.projection_kind), camera.aspect_ratio,
        camera.orthographic_width_m, camera.orthographic_height_m, camera.reflected_y, camera.medium_absorption.x,
        camera.medium_absorption.y, camera.medium_absorption.z, camera.medium_scattering.x, camera.medium_scattering.y,
        camera.medium_scattering.z, camera.medium_anisotropy);
}

void apply_graphics_policy(scene::DiagnosticsSettings const& settings) {
    graphics::configure_graphics_diagnostics({.gpu_timestamps = settings.enabled && settings.gpu_timestamps,
                                              .gpu_markers = settings.enabled && settings.gpu_markers,
                                              .resource_events = settings.enabled && settings.resource_events,
                                              .ray_counters = settings.enabled && settings.ray_counters,
                                              .api_validation = settings.api_validation,
                                              .gpu_validation = settings.gpu_validation,
                                              .dred_breadcrumbs = settings.dred_breadcrumbs,
                                              .dred_page_faults = settings.dred_page_faults,
                                              .dred_contexts = settings.dred_contexts});
}

} // namespace

void finalize_render_manifest(diagnostics::CaptureManifest& manifest, diagnostics::CaptureWindow const& window,
                              std::map<std::uint64_t, std::string> const& view_sources) {
    using Identity = std::tuple<std::uint64_t, std::uint64_t, std::uint64_t>;
    std::set<Identity>                                wanted;
    std::set<std::pair<std::uint64_t, std::uint64_t>> populations;
    for (auto const& frame : window.frames) {
        if (frame.kind != diagnostics::FrameKind::Scene || frame.status != diagnostics::Status::Valid || frame.reused_image ||
            frame.generated || frame.begin < window.begin || frame.end > window.end) {
            continue;
        }
        wanted.emplace(frame.renderer_id, frame.recording_id, frame.scene_image_id);
        populations.insert(frame.view_id != 0 ? std::pair(frame.host_id, frame.view_id) : std::pair(std::uint64_t{0}, frame.renderer_id));
    }
    for (auto key : {"camera", "settings", "effective_settings", "extent", "integrator"}) {
        manifest.workload[key] = "unknown";
    }
    manifest.workload.erase("display_extent");
    manifest.workload.erase("output");
    manifest.metadata["completed_workload_frames"] = std::to_string(wanted.size());
    manifest.metadata["completed_workload_populations"] = std::to_string(populations.size());
    if (populations.size() != 1) {
        manifest.metadata["completed_workload"] = wanted.empty()
                                                      ? "No completed Scene frame fully inside this capture window"
                                                      : "Multiple captured Scene populations; exact workload identity unavailable";
        return;
    }
    auto const                                            frames = renderer::completed_diagnostics_history();
    std::set<std::string>                                 cameras, settings, effective, extents, integrators;
    std::shared_ptr<renderer::CompletedRenderFrame const> last;
    for (auto const& frame : frames) {
        if (frame->status != diagnostics::Status::Valid || frame->record_begin_ticks < window.begin ||
            frame->record_end_ticks > window.end || !wanted.erase({frame->renderer_id, frame->recording_id, frame->frame_id})) {
            continue;
        }
        cameras.insert(camera_text(frame->camera));
        settings.insert(frame_settings(frame->plan.requested));
        effective.insert(frame_settings(frame->plan.effective));
        extents.insert(std::format("{}x{}/{}x{}", frame->render_width, frame->render_height, frame->display_width, frame->display_height));
        integrators.insert(frame->integrator);
        last = frame;
    }
    if (!wanted.empty() || !last) {
        manifest.metadata["completed_workload"] =
            "Captured Scene packet missing from bounded completed history; exact workload identity unavailable";
        manifest.metadata["missing_completed_workload_packets"] = std::to_string(wanted.size());
        return;
    }
    if (!view_sources.empty()) {
        auto source = view_sources.find(last->context.view_id);
        manifest.workload["scene"] = source == view_sources.end() ? "unknown" : source->second;
    }
    manifest.workload["camera"] = document_json::Json(cameras).dump();
    manifest.workload["settings"] = document_json::Json(settings).dump();
    manifest.workload["effective_settings"] = document_json::Json(effective).dump();
    manifest.workload["extent"] = document_json::Json(extents).dump();
    manifest.workload["integrator"] = document_json::Json(integrators).dump();
    manifest.metadata["completed_workload"] = "Exact captured Scene tuples and window; one population, all immutable packets retained";
    manifest.metadata["completed_history_capacity"] = "512";
    auto const identity =
        native_adapter_identity(LUID{.LowPart = last->adapter_luid_low, .HighPart = static_cast<LONG>(last->adapter_luid_high)});
    for (auto const& [key, value] : identity)
        manifest.metadata[key] = value;
}

double completed_scene_ms(renderer::CompletedRenderFrame const& frame) {
    double result = 0;
    for (std::size_t index = 0; index < frame.timings.available.size(); ++index) {
        if (frame.timings.available[index]) {
            result += frame.timings.milliseconds[index];
        }
    }
    return result;
}

std::shared_ptr<renderer::CompletedRenderFrame const> DiagnosticsView::selected_frame() const {
    return selected_render ? selected_render : latest_document_frame();
}

void DiagnosticsView::freeze(bool value) {
    if (value == frozen) {
        return;
    }
    if (value) {
        frozen_snapshot = live;
        selected_render = selected_frame();
    } else {
        frozen_snapshot.reset();
        selected_render.reset();
    }
    frozen = value;
    ++revision;
}

void apply_diagnostics_policy(scene::DiagnosticsSettings const& settings) {
    scene::validate_diagnostics_settings(settings);
    diagnostics::recorder().configure({.enabled = settings.enabled,
                                       .cpu_scopes = settings.cpu_scopes,
                                       .sparse_events = settings.sparse_events,
                                       .tracy_cpu = settings.tracy_cpu,
                                       .measure_observer_cost = settings.observer_cost,
                                       .event_capacity = settings.event_capacity,
                                       .frame_capacity = settings.frame_capacity,
                                       .capture_event_limit = settings.capture_event_limit,
                                       .capture_frame_limit = settings.capture_frame_limit,
                                       .pre_trigger_ms = settings.pre_trigger_ms,
                                       .post_trigger_ms = settings.post_trigger_ms,
                                       .spike_threshold_ms = settings.spike_threshold_ms});
    apply_graphics_policy(settings);
}

EditorDiagnostics::EditorDiagnostics(graphics::Device& device, std::filesystem::path capture_root, std::filesystem::path shaders)
    : device_(device), root_(std::move(capture_root)), shaders_(std::move(shaders)) {
    view_->captures_available = root_.is_absolute();
    if (!view_->captures_available) {
        root_.clear();
        view_->message = capture_folder_unavailable;
    }
    view_->caps = device.capabilities();
    auto const effective = device.diagnostics_status();
    view_->command = [this](DiagnosticsAction requested) { action(requested); };
    auto const adapter = device.native().GetAdapterLuid();
    auto const identity = native_adapter_identity(adapter);
    view_->device = {{"Adapter LUID", std::format("{:08x}:{:08x}", static_cast<unsigned>(adapter.HighPart), adapter.LowPart)},
                     {"Native device", identity.at("device")},
                     {"Native driver", identity.at("driver")},
                     {"CPU clock", diagnostics::clock_provider().name},
                     {"Tracy", diagnostics::tracy_compiled() ? "Compiled; connection is shown live" : "Not compiled"},
                     {"PIX GPU markers", graphics::pix_markers_compiled() ? "Compiled" : "Not compiled"},
                     {"AMD ADLX", graphics::AdlxTelemetry::compiled() ? "Compiled; opt in under Project Diagnostics" : "Not compiled"},
                     {"Display observations", "Not recorded in-process; import an external PresentMon capture"},
                     {"Hardware counters", "Explicit external GPA/RGP capture; replay results are separate from live timings"},
                     {"External workflows", "tools/profiling/diagnostics_tools.py"},
                     {"Effective D3D12 debug layer", effective.api_validation ? "On" : "Off"},
                     {"Effective GPU validation", effective.gpu_validation ? "On" : "Off"},
                     {"Effective DRED breadcrumbs", effective.dred_breadcrumbs ? "On" : "Off"},
                     {"Effective DRED page faults", effective.dred_page_faults ? "On" : "Off"},
                     {"Effective DRED contexts", effective.dred_contexts ? "On" : "Off"}};
}

EditorDiagnostics::~EditorDiagnostics() { view_->command = {}; }

void EditorDiagnostics::configure(scene::ProjectRenderSettings const& settings, std::filesystem::path project, std::uint64_t generation,
                                  bool unsaved) {
    if (configured_ && settings == project_settings_ && project == project_ && generation == generation_ && unsaved == unsaved_) {
        return;
    }
    auto const& requested = settings.diagnostics;
    bool const  was_configured = configured_;
    bool const  render_changed = !configured_ || settings.values != project_settings_.values || generation != generation_;
    bool const  diagnostics_changed = !configured_ || requested != project_settings_.diagnostics;
    // Startup can already have installed the same project policy. Reapplying it
    // would create a spurious configuration boundary in the startup capture.
    if (collection_key(requested) != collection_key(diagnostics::recorder().settings())) {
        apply_diagnostics_policy(requested);
    } else {
        apply_graphics_policy(requested);
    }
    if (render_changed) {
        settings_revision_ = diagnostics::next_id();
    }
    configure_telemetry(requested);
    project_settings_ = settings;
    project_ = std::move(project);
    generation_ = generation;
    view_->settings = requested;
    if (!requested.enabled) {
        view_->recorder_storage.reset();
    }
    configured_ = true;
    unsaved_ = unsaved;
    next_telemetry_ = 0;
    next_poll_ = 0;
    if (was_configured && render_changed) {
        diagnostics::instant("Render settings changed", diagnostics::Category::Scene, {}, settings_revision_);
    }
    if (diagnostics_changed) {
        diagnostics::instant(was_configured ? "Diagnostics settings changed" : "Project diagnostics policy", diagnostics::Category::Capture,
                             encode_diagnostics_settings(requested), settings_revision_);
    }
    ++view_->revision;
}

void EditorDiagnostics::configure_telemetry(scene::DiagnosticsSettings const& requested) {
    auto const& previous = project_settings_.diagnostics;
    if (!configured_ || requested.enabled != previous.enabled || requested.adlx_telemetry != previous.adlx_telemetry ||
        requested.telemetry_interval_ms != previous.telemetry_interval_ms || sensor_mask(requested) != sensor_mask(previous)) {
        adlx_.reset();
        if (requested.enabled && requested.adlx_telemetry) {
            adlx_ = std::make_unique<graphics::AdlxTelemetry>(device_.native().GetAdapterLuid(), requested.telemetry_interval_ms,
                                                              sensor_mask(requested));
        }
        view_->vendor = {};
    }
}

renderer::RenderDiagnosticContext EditorDiagnostics::context(std::uint64_t host, std::uint64_t view, std::uint64_t update) const {
    return {
        .view_id = view, .host_id = host, .update_id = update, .project_generation = generation_, .settings_revision = settings_revision_};
}

void EditorDiagnostics::register_view(std::uint64_t view, std::string source) { view_sources_[view] = std::move(source); }

void EditorDiagnostics::consume(std::shared_ptr<renderer::CompletedRenderFrame const> frame) {
    if (!frame)
        return;
    view_->render_frames.push_back(std::move(frame));
    while (view_->render_frames.size() > std::min<std::size_t>(project_settings_.diagnostics.frame_capacity, 1024)) {
        view_->render_frames.pop_front();
    }
    auto const& completed = *view_->render_frames.back();
    bool const  selected = view_->matches_document_frame(completed.context);
    if (view_->next_frame && selected) {
        diagnostics::sessions().stop();
        view_->next_frame = false;
        view_->message = "Captured the next completed scene frame; export is running.";
    }
    if (view_->armed_spike && selected && completed.gpu.status == diagnostics::Status::Valid &&
        completed_scene_ms(completed) > project_settings_.diagnostics.spike_threshold_ms) {
        start_capture(true, false);
    }
    ++view_->revision;
}

void EditorDiagnostics::sample_telemetry() {
    auto const& policy = project_settings_.diagnostics;
    if (!policy.enabled) {
        return;
    }
    auto const storage = diagnostics::recorder().storage();
    view_->recorder_storage = storage;
    diagnostics::counter("Recorder live CPU storage", static_cast<double>(storage.implementation_bytes + storage.history_live_bytes),
                         "bytes", diagnostics::Category::Memory);
    diagnostics::counter("Recorder peak CPU storage", static_cast<double>(storage.implementation_bytes + storage.history_peak_bytes),
                         "bytes", diagnostics::Category::Memory);
    if (policy.process_memory) {
        view_->process = process_.sample();
        if (view_->process.memory_valid) {
            diagnostics::counter("Process private commit", static_cast<double>(view_->process.private_commit_bytes), "bytes",
                                 diagnostics::Category::Memory);
            diagnostics::counter("Process working set", static_cast<double>(view_->process.working_set_bytes), "bytes",
                                 diagnostics::Category::Memory);
            diagnostics::counter("Process page faults", static_cast<double>(view_->process.page_faults), "count",
                                 diagnostics::Category::Memory);
        }
        if (view_->process.cpu_core_percent) {
            diagnostics::counter("Process CPU (100%=one logical core)", *view_->process.cpu_core_percent, "%",
                                 diagnostics::Category::Device);
        }
    } else {
        view_->process = {};
    }
    view_->gpu_memory = policy.gpu_memory ? std::optional{device_.gpu_memory_snapshot()} : std::nullopt;
    view_->upload = device_.upload_staging_stats();
    auto const tasks = core::task_stats();
    diagnostics::counter("Task worker slots in use", tasks.reserved, "workers", diagnostics::Category::General);
    diagnostics::counter("Simulation tasks queued", tasks.waiting_simulation, "tasks", diagnostics::Category::General);
    diagnostics::counter("Interactive tasks queued", tasks.waiting_interactive, "tasks", diagnostics::Category::General);
    diagnostics::counter("Background tasks queued", tasks.waiting_background, "tasks", diagnostics::Category::General);
    diagnostics::counter("Tasks outstanding", static_cast<double>(tasks.outstanding), "tasks", diagnostics::Category::General);
    diagnostics::counter("Tasks running", static_cast<double>(tasks.active), "tasks", diagnostics::Category::General);
    diagnostics::counter("Tasks completed", static_cast<double>(tasks.completed), "tasks", diagnostics::Category::General);
    diagnostics::counter("Tasks rejected", static_cast<double>(tasks.rejected), "tasks", diagnostics::Category::General);
    if (auto const& memory = view_->gpu_memory) {
        auto const memory_counter = [](std::string_view const name, std::uint64_t const bytes) {
            diagnostics::counter(name, static_cast<double>(bytes), "bytes", diagnostics::Category::Memory);
        };
        if (memory->local) {
            memory_counter("DXGI local usage", memory->local->current.usage_bytes);
            memory_counter("DXGI local budget", memory->local->current.budget_bytes);
            memory_counter("DXGI local sampled peak usage", memory->local->peak_usage_bytes);
        }
        if (memory->nonlocal) {
            memory_counter("DXGI nonlocal usage", memory->nonlocal->current.usage_bytes);
            memory_counter("DXGI nonlocal budget", memory->nonlocal->current.budget_bytes);
            memory_counter("DXGI nonlocal sampled peak usage", memory->nonlocal->peak_usage_bytes);
        }
        memory_counter("GPU backing bytes", memory->backing_bytes);
        diagnostics::counter("GPU backing blocks", static_cast<double>(memory->block_count), "blocks", diagnostics::Category::Memory);
        memory_counter("GPU allocation bytes", memory->total.allocated_bytes);
        memory_counter("GPU pending retirement bytes", memory->total.pending_retirement_bytes);
        diagnostics::counter("GPU optional range reuses", static_cast<double>(memory->admission.reuses), "allocations",
                             diagnostics::Category::Memory);
        memory_counter("GPU optional growth reserved", memory->admission.reserved_growth_bytes);
        memory_counter("GPU peak optional request", memory->admission.peak_requested_bytes);
        memory_counter("GPU peak optional growth", memory->admission.peak_growth_bytes);
        memory_counter("GPU peak allocation bytes", memory->total.peak_allocated_bytes);
    }
    if (adlx_) {
        view_->vendor = adlx_->latest();
        if (view_->vendor.end_qpc != last_vendor_qpc_) {
            last_vendor_qpc_ = view_->vendor.end_qpc;
            auto const& sample = view_->vendor;
            bool const  missing_epoch = sample.source_epoch_ms <= 0;
            bool const  uncertain_alignment = missing_epoch || sample.source_clock_discontinuity;
            auto const  detail = sample.source_clock_discontinuity
                                     ? "QPC read bracket valid; source clock discontinuous; alignment uncertain"
                                 : missing_epoch ? "QPC read bracket valid; source epoch missing; alignment uncertain"
                                                 : "QPC read bracket; source epoch observed, not a calibrated GPU timestamp";
            bool        recorded_metric = false;
            for (auto const& metric : view_->vendor.metrics) {
                if (metric.value && metric.status == graphics::VendorStatus::Available) {
                    auto event = diagnostics::make_event(diagnostics::EventKind::Telemetry, diagnostics::Category::Device,
                                                         "ADLX " + metric.name, detail);
                    event.begin = view_->vendor.begin_qpc;
                    event.end = view_->vendor.end_qpc;
                    event.value = *metric.value;
                    event.payload = {view_->vendor.qpc_frequency,
                                     missing_epoch ? 0 : static_cast<std::uint64_t>(view_->vendor.source_epoch_ms),
                                     view_->vendor.requested_interval_ms, view_->vendor.effective_interval_ms};
                    diagnostics::set_unit(event, metric.unit);
                    static_cast<void>(diagnostics::record(event));
                    recorded_metric = true;
                }
            }
            if (recorded_metric && uncertain_alignment) {
                auto alignment = diagnostics::make_event(diagnostics::EventKind::Diagnostic, diagnostics::Category::Device,
                                                         "ADLX source clock alignment", detail);
                alignment.begin = sample.begin_qpc;
                alignment.end = sample.end_qpc;
                alignment.status = diagnostics::Status::Error;
                alignment.payload = {sample.qpc_frequency, missing_epoch ? 0 : static_cast<std::uint64_t>(sample.source_epoch_ms),
                                     sample.source_clock_discontinuity ? 1U : 0U, missing_epoch ? 1U : 0U};
                static_cast<void>(diagnostics::record(alignment));
            }
        }
    }
}

void EditorDiagnostics::check_spikes(diagnostics::Snapshot const& snapshot) {
    for (auto const& frame : snapshot.frames) {
        if (frame.sequence <= spike_frame_sequence_) {
            continue;
        }
        spike_frame_sequence_ = frame.sequence;
        if (view_->armed_spike && frame.kind == diagnostics::FrameKind::Editor &&
            frame.cpu_elapsed_ms > project_settings_.diagnostics.spike_threshold_ms) {
            start_capture(true, false);
        }
    }
}

bool EditorDiagnostics::poll(platform::SystemLoad system, bool visible) {
    auto const now = diagnostics::now();
    if (now < next_poll_) {
        return false;
    }
    next_poll_ = now + ticks(200);
    TAJS_PROFILE_SCOPE_CATEGORY("Diagnostics snapshot", diagnostics::Category::Capture);
    if (now >= next_telemetry_) {
        view_->system = project_settings_.diagnostics.system_load ? system : platform::SystemLoad{};
        if (project_settings_.diagnostics.system_load && system.sampled_qpc != 0) {
            for (auto const& [name, value] :
                 {std::pair{"Whole-system CPU", system.cpu}, std::pair{"Busiest selected-adapter engine", system.gpu}}) {
                auto event = diagnostics::make_event(diagnostics::EventKind::Telemetry, diagnostics::Category::Device, name,
                                                     "PDH sample across processes; not engine-only utilization");
                event.begin = system.interval_begin_qpc;
                event.end = system.sampled_qpc;
                event.value = value;
                event.status = value < 0 ? diagnostics::Status::Unsupported : diagnostics::Status::Valid;
                event.payload[0] = system.qpc_frequency;
                diagnostics::set_unit(event, "%");
                static_cast<void>(diagnostics::record(event));
            }
        }
        sample_telemetry();
        next_telemetry_ = now + ticks(project_settings_.diagnostics.telemetry_interval_ms);
    }
    view_->session = diagnostics::sessions().progress();
    if (view_->session.state == diagnostics::SessionState::Complete && session_seen_ != view_->session.session_id) {
        session_seen_ = view_->session.session_id;
        view_->message = "Capture saved: " + path_text(view_->session.directory);
        if (!worker_.valid()) {
            refresh_captures();
        }
    } else if (view_->session.state == diagnostics::SessionState::Failed) {
        view_->message = view_->session.error;
    }
    if (worker_.valid() && worker_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        try {
            auto result = worker_.get();
            if (!result.captures.empty() || !result.comparison) {
                view_->captures = std::move(result.captures);
                view_->compare_before.reset();
                view_->compare_after.reset();
            }
            if (result.comparison) {
                view_->comparison = std::move(result.comparison);
            }
            view_->message = std::move(result.message);
        } catch (std::exception const& error) {
            view_->message = error.what();
        }
        view_->worker_busy = false;
    }
    if (visible || view_->armed_spike || !view_->live) {
        auto snapshot = std::make_shared<diagnostics::Snapshot const>(diagnostics::recorder().snapshot());
        check_spikes(*snapshot);
        view_->live = std::move(snapshot);
    }
    ++view_->revision;
    return true;
}

std::filesystem::path EditorDiagnostics::next_directory(std::string_view kind) const {
    if (!view_->captures_available) {
        throw std::runtime_error(capture_folder_unavailable);
    }
    auto const date = std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now());
    return root_ / std::format("{:%Y%m%dT%H%M%S}Z-{}-{}", date, kind, diagnostics::next_id());
}

diagnostics::CaptureManifest EditorDiagnostics::manifest() const {
    diagnostics::CaptureManifest result;
    result.session_name = "Editor diagnostics";
    result.metadata["project"] = path_text(project_);
    result.metadata["shader_directory"] = path_text(shaders_);
    if (!project_.empty() && !unsaved_) {
        result.metadata["project_directory"] = path_text(project_.parent_path());
    }
    result.metadata["scene_draft_state"] = unsaved_ ? "unsaved: on-disk asset identity cannot qualify this scene" : "saved";
    std::wstring executable(32768, L'\0');
    auto const   length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (length != 0 && length < executable.size()) {
        executable.resize(length);
        result.metadata["executable_path"] = path_text(executable);
    }
    result.metadata["project_generation"] = std::to_string(generation_);
    result.metadata["adapter_luid"] = view_->device.front().second;
    auto const identity = native_adapter_identity(device_.native().GetAdapterLuid());
    result.metadata["device"] = identity.at("device");
    result.metadata["driver"] = identity.at("driver");
    result.workload["scene"] = project_.empty() ? "unsaved" : path_text(project_);
#if defined(TAJS_SOURCE_REVISION)
    result.metadata["source_revision"] = TAJS_SOURCE_REVISION;
#endif
#if defined(TAJS_SOURCE_DIRTY)
    result.metadata["source_dirty"] = TAJS_SOURCE_DIRTY;
#endif
#if defined(TAJS_BUILD_CONFIGURATION)
    result.metadata["build_configuration"] = TAJS_BUILD_CONFIGURATION;
#endif
    result.metadata["adlx_driver_version"] = view_->vendor.driver_version;
    result.metadata["adlx_software_version"] = view_->vendor.software_version;
    result.metadata["adlx_source_epoch_ms"] = std::to_string(view_->vendor.source_epoch_ms);
    result.metadata["adlx_source_clock_discontinuity"] = view_->vendor.source_clock_discontinuity ? "true" : "false";
    result.instrumentation["adlx_time_alignment"] = "QPC read brackets; source epoch is provenance, not calibrated GPU time";
    result.workload["settings"] = scene::encode_render_settings(project_settings_.values);
    result.workload["phase"] = "interactive";
    result.workload["cache_state"] = "unknown";
    result.instrumentation["diagnostics_settings"] = scene::encode_diagnostics_settings(project_settings_.diagnostics);
    result.instrumentation["tracy_compiled"] = diagnostics::tracy_compiled() ? "true" : "false";
    result.instrumentation["tracy_connected"] = diagnostics::tracy_connected() ? "true" : "false";
    result.instrumentation["clock"] = diagnostics::clock_provider().name;
    result.instrumentation["display_observations"] = "not_recorded";
    if (auto const frame = view_->latest_document_frame()) {
        if (auto source = view_sources_.find(frame->context.view_id); source != view_sources_.end()) {
            result.workload["scene"] = source->second;
        }
        result.workload["camera"] = camera_text(frame->camera);
        result.workload["extent"] = std::format("{}x{}", frame->render_width, frame->render_height);
        result.workload["display_extent"] = std::format("{}x{}", frame->display_width, frame->display_height);
        result.workload["integrator"] = frame->integrator;
        result.metadata["scene_revision"] = std::to_string(frame->scene_revision);
        result.metadata["settings_revision"] = std::to_string(frame->context.settings_revision);
        result.workload["output"] = std::to_string(static_cast<unsigned>(frame->plan.requested.output));
    }
    return result;
}

void EditorDiagnostics::start_capture(bool triggered, bool next_frame) {
    diagnostics::SessionRequest request{
        .directory = next_directory(triggered    ? "spike"
                                    : next_frame ? "frame"
                                                 : "session"),
        .manifest = manifest(),
        .enrich_manifest = tajs::project::enrich_manifest,
        .finalize_manifest = [sources = view_sources_](diagnostics::CaptureManifest& manifest, diagnostics::CaptureWindow const& window) {
            finalize_render_manifest(manifest, window, sources);
        }};
    std::string error;
    bool const  started =
        triggered ? diagnostics::sessions().trigger(std::move(request), &error) : diagnostics::sessions().start(std::move(request), &error);
    if (!started) {
        view_->message = error;
        return;
    }
    view_->armed_spike = false;
    view_->next_frame = next_frame;
    view_->message = next_frame  ? "Waiting for the next naturally completed scene frame."
                     : triggered ? "Spike captured; collecting the post-trigger window."
                                 : "Recording native CPU scopes and frame summaries.";
}

void EditorDiagnostics::export_history(bool startup) {
    if (worker_.valid()) {
        view_->message = "Wait for the current export or comparison.";
        return;
    }
    auto data = retained_history(diagnostics::recorder().snapshot(), manifest(), startup);
    auto directory = next_directory(startup ? "startup" : "history");
    auto root = root_;
    worker_ = core::async(core::Priority::Background, [data = std::move(data), directory = std::move(directory), root = std::move(root),
                                                       sources = view_sources_, startup] {
        auto enriched = data;
        tajs::project::enrich_manifest(enriched.manifest);
        if (!startup)
            finalize_render_manifest(enriched.manifest, {.begin = data.begin, .end = data.end, .frames = data.frames}, sources);
        diagnostics::export_session(enriched, directory);
        return WorkerResult{.captures = capture_catalog(root), .comparison = {}, .message = "Exported " + path_text(directory)};
    });
    view_->worker_busy = true;
}

void EditorDiagnostics::refresh_captures() {
    if (!view_->captures_available) {
        view_->message = capture_folder_unavailable;
        return;
    }
    if (worker_.valid()) {
        return;
    }
    try {
        worker_ = core::async(core::Priority::Background, [root = root_] {
            return WorkerResult{.captures = capture_catalog(root), .comparison = {}, .message = "Local capture history refreshed."};
        });
        view_->worker_busy = true;
    } catch (std::exception const& error) {
        view_->message = error.what();
    }
}

void EditorDiagnostics::action(DiagnosticsAction requested) {
    try {
        if (requested != DiagnosticsAction::Stop && !view_->captures_available) {
            throw std::runtime_error(capture_folder_unavailable);
        }
        switch (requested) {
            case DiagnosticsAction::Record:
                start_capture(false, false);
                break;
            case DiagnosticsAction::Stop:
                diagnostics::sessions().stop();
                view_->armed_spike = view_->next_frame = false;
                break;
            case DiagnosticsAction::Export:
                export_history(false);
                break;
            case DiagnosticsAction::ExportStartup:
                export_history(true);
                break;
            case DiagnosticsAction::NextFrame:
                start_capture(false, true);
                break;
            case DiagnosticsAction::ArmSpike:
                view_->armed_spike = !view_->armed_spike;
                if (auto snapshot = view_->live; snapshot && !snapshot->frames.empty()) {
                    spike_frame_sequence_ = snapshot->frames.back().sequence;
                }
                view_->message =
                    view_->armed_spike ? "Armed for a new CPU update or completed scene GPU spike." : "Spike capture disarmed.";
                break;
            case DiagnosticsAction::RefreshCaptures:
                refresh_captures();
                break;
            case DiagnosticsAction::Compare: {
                if (worker_.valid() || !view_->compare_before || !view_->compare_after || *view_->compare_before == *view_->compare_after) {
                    view_->message = "Select two different saved captures.";
                    break;
                }
                if (view_->captures.at(*view_->compare_before).incomplete || view_->captures.at(*view_->compare_after).incomplete) {
                    view_->message =
                        "Incomplete captures are inspection evidence, not a completed A/B comparison. Use TajsEngine --diagnostics inspect SESSION --allow-incomplete.";
                    break;
                }
                auto before = view_->captures.at(*view_->compare_before).directory;
                auto after = view_->captures.at(*view_->compare_after).directory;
                worker_ = core::async(core::Priority::Background, [before = std::move(before), after = std::move(after)] {
                    auto result = diagnostics::compare_sessions(diagnostics::read_session(before), diagnostics::read_session(after));
                    return WorkerResult{.captures = {},
                                        .comparison = std::make_shared<diagnostics::SessionComparison const>(std::move(result)),
                                        .message = "Comparison loaded; review workload differences before interpreting deltas."};
                });
                view_->worker_busy = true;
                break;
            }
            case DiagnosticsAction::OpenCaptureFolder:
                if (!project_settings_.diagnostics.external_tools) {
                    view_->message = "External integration is disabled in Project Diagnostics.";
                    break;
                }
                std::filesystem::create_directories(root_);
                if (reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", root_.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32) {
                    throw std::runtime_error("Could not open the capture directory.");
                }
                break;
        }
    } catch (std::exception const& error) {
        view_->message = error.what();
    }
    ++view_->revision;
}
} // namespace tajs::editor
