#include "tools/capture/experiment_storage.h"

#include "engine/graphics/diagnostics/adapter_identity.h"
#include "engine/platform/diagnostics/artifact_identity.h"
#include "engine/renderer/frame/renderer.h"
#include "engine/renderer/frame/settings_report.h"
#include "tools/capture/capture.h"
#include "tajs_build_identity.h"

#include <chrono>
#include <format>
#include <fstream>
#include <ostream>

namespace tajs::capture {
namespace fs = std::filesystem;
namespace {
using document_json::Json;
using Clock = std::chrono::steady_clock;

double elapsed_ms(Clock::time_point start) { return std::chrono::duration<double, std::milli>(Clock::now() - start).count(); }

Json environment(graphics::Device& device, fs::path const& executable, fs::path const& shaders) {
    auto const  adapter = graphics::adapter_identity(device.native().GetAdapterLuid());
    auto const& status = device.diagnostics_status();
    Json        record = {{"configuration", TAJS_BUILD_CONFIGURATION},
                          {"executable_sha256", platform::diagnostics::file_sha256(executable)},
                          {"shaders_sha256", platform::diagnostics::shader_sha256(shaders)},
                          {"adapter", adapter.at("device")},
                          {"driver", adapter.at("driver")},
                          {"api_validation", status.api_validation},
                          {"gpu_validation", status.gpu_validation}};
#ifdef TAJS_SOURCE_REVISION
    record["commit"] = TAJS_SOURCE_REVISION;
    record["dirty"] = Json::parse(TAJS_SOURCE_DIRTY);
#endif
    return record;
}

Json observe_conditions(fs::path const& root, fs::path const& destination, Json const& current, std::string const& identity) {
    auto const original = root / "first";
    Json       changes = Json::array();
    if (fs::absolute(destination).lexically_normal() == fs::absolute(original).lexically_normal()) {
        return changes;
    }
    if (!fs::is_regular_file(original / "run.json")) {
        changes.push_back("Original run unavailable");
        return changes;
    }
    auto const previous = storage::read_json(original / "run.json");
    if (previous.at("input_identity").get<std::string>() != identity) {
        throw std::runtime_error("Original run used a different experiment definition or input revision.");
    }
    auto const& before = previous.at("conditions");
    for (auto const& [key, value] : current.items()) {
        if (!before.contains(key) || before.at(key) != value) {
            changes.push_back(key);
        }
    }
    if (current.at("driver") == "unavailable") {
        changes.push_back("Driver could not be verified");
    }
    return changes;
}

std::vector<renderer::FrameOptions> frames_for(Experiment const& experiment, ExperimentVariant variant) {
    // Use fixed source geometry, entire mip chains and native pixel centers.
    // The full authored settings stay available to the regular override report.
    auto settings = experiment.settings;
    settings.primary_visibility = variant.primary;
    settings.lighting_transport = scene::LightingTransport::Composable;
    settings.reconstruction_enabled = false;
    settings.frame_generation = false;
    settings.eye_adaptation = false;
    settings.static_mesh_lod_enabled = false;
    settings.path_fixed_lod = false;
    settings.mesh_cluster_culling = false;
    settings.mesh_paging_enabled = false;
    settings.gpu_geometry = false;
    settings.terrain_cell_proxies = false;
    settings.mip_streaming_enabled = false;
    auto frame = renderer::frame_options(settings);
    frame.intent = experiment.settings;
    frame.presentation_supported = false;
    frame.technique = variant.shadows;
    frame.debug_light = experiment.light_slot;
    std::vector<renderer::FrameOptions> frames;
    auto const                          add = [&](renderer::Output output) {
        renderer::select_frame_output(frame, output);
        frames.push_back(frame);
    };
    for (auto output : required_outputs) {
        add(output);
    }
    for (auto output : experiment.diagnostics) {
        add(output);
    }
    return frames;
}

Json observe_frame(renderer::Renderer const& renderer, FrameReport const& result, double wall_ms, renderer::GeometryPublication generation,
                   unsigned width, unsigned height) {
    auto const& plan = result.plan;
    auto const  packet = renderer.latest_completed_frame();
    if (!packet || packet->frame_id != renderer.last_recorded_frame_id() || packet->status != diagnostics::Status::Valid) {
        throw std::runtime_error("The experiment is missing its completed frame record.");
    }
    if (renderer.geometry_publication() != generation || packet->scene_revision != generation.scene_revision ||
        packet->render_width != width || packet->render_height != height || plan.effective.temporal_antialiasing ||
        plan.effective.fsr_quality != 0 || plan.effective.mesh_page_budget_kib || plan.effective.static_mesh_lod_error_pixels > 0 ||
        result.pages.pending_sources || result.pages.unmet_pages || result.material_mips.pending || result.material_mips.resident_mip ||
        result.material_mips.gpu_admission_blocked) {
        throw std::runtime_error("Cannot hold full detail and one publication for all requested outputs. The set is incompatible.");
    }
    auto const report = renderer::settings_report(plan);
    auto const gpu = packet->scene_gpu_ms();
    Json       row = {{"available", plan.available()},
                      {"renderer_id", packet->renderer_id},
                      {"frame_id", packet->frame_id},
                      {"submission_id", packet->submission_id},
                      {"settings_identity", packet->render_settings_identity},
                      {"scene_revision", packet->scene_revision},
                      {"draws", result.completed_draws},
                      {"primary_samples_per_pixel", 1},
                      {"capture_ms", wall_ms},
                      {"final_gpu_ms", gpu ? Json(*gpu) : Json(nullptr)},
                      {"providers", Json::parse(report.providers)},
                      {"fallbacks", Json::parse(report.fallback_reasons)},
                      {"denied_resources", Json::parse(report.denied_resources)},
                      {"overrides", Json::parse(report.view_overrides)},
                      {"primary", plan.primary.effective == renderer::FrameProvider::Unavailable
                                      ? Json(nullptr)
                                      : Json(storage::primary_key(plan.effective.primary_visibility))},
                      {"shadows", plan.visibility.effective == renderer::FrameProvider::Unavailable
                                      ? Json(nullptr)
                                      : Json(storage::shadow_key(plan.effective.technique))}};
    if (plan.available()) {
        row["image"] = result.display.generic_string();
        row["raw"] = (result.entity_ids.empty() ? result.linear : result.entity_ids).generic_string();
    } else {
        row["reason"] = renderer::fallback_id(plan.output_producer.fallback);
        row["primary_samples_per_pixel"] = 0;
    }
    return row;
}

Json capture_variant(graphics::Device& device, fs::path const& shaders, fs::path const& directory, PreservedExperiment const& source,
                     scene::RenderWorldSnapshot const& world, std::string const& side, ExperimentVariant variant) {
    auto const&        e = source.definition;
    auto const         frames = frames_for(e, variant);
    renderer::Renderer renderer(device, shaders, {}, renderer::RendererLifetime::WaitForIdle, e.settings.ray_geometry_mode,
                                e.settings.ray_build());
    renderer.resize(e.width, e.height);
    CaptureReport report{.width = e.width, .height = e.height};
    auto&         scene_report = report.scenes.emplace_back();
    scene_report.path = "experiment.json";
    scene_report.entities = source.database.find(e.scene)->get<assets::SceneAsset>()->graph.size();
    auto const start = Clock::now();
    scene_report.uploads = renderer.set_capture_world(world, frames);
    scene_report.publication_ms = elapsed_ms(start);
    scene_report.pending_at_publication = renderer.mesh_lods().paging.pending_sources;
    scene_report.staging = device.upload_staging_stats();
    renderer.reset_surface_history();
    auto const     generation = renderer.geometry_publication();
    CaptureOptions options{};
    options.width = e.width;
    options.height = e.height;
    options.linear_capture = true;
    options.viewport_outputs = true;
    Json records = Json::object();
    for (auto const& frame : frames) {
        auto const key = storage::output_key(frame.output);
        auto const begin = Clock::now();
        auto&      observation = scene_report.captures.emplace_back(
            capture_frame(device, renderer, e.camera, e.camera_entity, frame, directory / (side + "-" + key), options));
        observation.display = observation.display.filename();
        observation.linear = observation.linear.filename();
        observation.entity_ids = observation.entity_ids.filename();
        records[key] = observe_frame(renderer, observation, elapsed_ms(begin), generation, e.width, e.height);
    }
    scene_report.gpu_memory = device.gpu_memory_snapshot();
    scene_report.footprints = renderer.footprints();
    for (auto const& texture : scene_report.footprints.textures) {
        if (texture.first_mip != 0 || (texture.stream && texture.stream->resident != 0)) {
            throw std::runtime_error("A full-resolution material texture could not be retained for the experiment.");
        }
    }
    auto const    path = side + "-capture.json";
    std::ofstream out;
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out.open(directory / path, std::ios::binary);
    write_capture_report(out, report);
    out.close();
    return {{"primary", storage::primary_key(variant.primary)},
            {"shadows", storage::shadow_key(variant.shadows)},
            {"report", path},
            {"observations", std::move(records)}};
}
} // namespace

void run_experiment(fs::path const& directory, fs::path const& destination, fs::path const& executable, fs::path const& shaders,
                    bool validation, std::wostream* progress) {
    auto const       source = load_experiment(directory);
    auto const&      e = source.definition;
    auto const       world = source.evaluate();
    graphics::Device device(validation);
    auto const       conditions = environment(device, executable, shaders);
    auto const       changes = observe_conditions(directory, destination, conditions, source.identity);
    if (progress && !changes.empty()) {
        *progress << L"Execution conditions differ or are unverified. See condition_changes in run.json.\n";
    }
    storage::publish_directory(destination, [&](fs::path const& staging) {
        Json run = {{"schema", 1},
                    {"started_utc", std::format("{:%FT%TZ}", std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()))},
                    {"input_identity", source.identity},
                    {"definition", storage::definition_record(e)},
                    {"conditions", conditions},
                    {"condition_changes", changes},
                    {"scene", assets::asset_id_string(e.scene)},
                    {"scene_name", source.database.find(e.scene)->name},
                    {"working_state", e.working_state},
                    {"width", e.width},
                    {"height", e.height},
                    {"sampling", "native pixel centers, separate diagnostic draws, fresh histories per variant"},
                    {"detail", "fixed source mesh, fixed camera terrain cut, full mip chains, no streaming"},
                    {"timing", "capture includes convergence, readbacks and encoding. GPU intervals cover the final draw only."},
                    {"reference", nullptr}};
        for (std::size_t i = 0; i < e.variants.size(); ++i) {
            auto const side = i == 0 ? "A" : "B";
            if (progress) {
                *progress << (i == 0 ? L"Capturing A\n" : L"Capturing B\n") << std::flush;
            }
            run["variants"][side] = capture_variant(device, shaders, staging, source, world, side, e.variants[i]);
        }
        if (platform::diagnostics::shader_sha256(shaders) != conditions.at("shaders_sha256").get<std::string>()) {
            throw std::runtime_error("Shader inputs changed during the experiment. No matched set was published.");
        }
        storage::compare_observations(staging, run);
        storage::write_json(staging / "run.json", run);
        fs::copy_file(shaders / "experiment.html", staging / "index.html");
        std::ofstream data;
        data.exceptions(std::ios::badbit | std::ios::failbit);
        data.open(staging / "run.js", std::ios::binary);
        data << "const run = " << run.dump(-1, ' ', true) << ";\n";
        data.close();
    });
    if (progress) {
        *progress << L"Comparison saved to " << (destination / "index.html").wstring() << L'\n';
    }
}
} // namespace tajs::capture
