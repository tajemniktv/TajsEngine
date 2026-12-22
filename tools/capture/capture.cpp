#include "engine/scene/scene_instances.h"
#include "tools/capture/capture.h"
#include "engine/renderer/frame/capture_refinement.h"
#include "tools/capture/source_model.h"

#include "engine/assets/native_import.h"

#include "engine/platform/png.h"
#include "engine/renderer/frame/renderer.h"
#include "engine/scene/render_world.h"
#include "thirdparty/nlohmann/json.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <format>
#include <fstream>
#include <limits>
#include <ostream>
#include <set>
#include <stdexcept>
#include <utility>

namespace tajs::capture {
static scene::Camera frame_bounds(scene::RenderWorldSnapshot const& world) {
    using namespace scene;
    using namespace DirectX;
    auto const minimum = XMLoadFloat3(&world.bounds.min);
    auto const maximum = XMLoadFloat3(&world.bounds.max);
    auto const center = minimum * 0.5F + maximum * 0.5F;
    XMFLOAT3   half_extent{};
    XMStoreFloat3(&half_extent, maximum * 0.5F - minimum * 0.5F);
    double const radius =
        std::hypot(static_cast<double>(half_extent.x), static_cast<double>(half_extent.y), static_cast<double>(half_extent.z));
    double const distance = radius > 0.0 ? radius * 2.65 : 0.25;
    double const far_distance = distance + radius * 2.0;
    if (!std::isfinite(far_distance) || far_distance > std::numeric_limits<float>::max()) {
        throw std::runtime_error("The model is too large to frame.");
    }
    auto const camera_offset = XMVector3Normalize(XMVectorSet(-0.28F, 0.18F, -1.0F, 0.0F));
    Camera     camera{};
    XMFLOAT3   position{};
    XMStoreFloat3(&position, center + camera_offset * static_cast<float>(distance));
    if (distance < 0.25 || far_distance > Camera::far_clip) {
        camera.near_distance_m = static_cast<float>(std::max(static_cast<double>(std::numeric_limits<float>::min()), distance * 0.001));
        camera.far_distance_m = static_cast<float>(far_distance);
    }
    XMFLOAT3 direction{};
    XMStoreFloat3(&direction, -camera_offset);
    camera.position = position;
    camera.yaw = std::atan2(direction.x, direction.z);
    camera.pitch = std::asin(std::clamp(direction.y, -1.0F, 1.0F));
    return camera;
}

scene::OpenedScene open_source_model(std::filesystem::path const& source) {
    using namespace scene;
    using namespace DirectX;
    OpenedScene opened{.document = create_default_scene(), .assets = {}};
    auto const  composition_asset = assets::import_model_scene(opened.assets, source, assets::load_model_source(source));
    static_cast<void>(place_scene_instance(opened.document, opened.assets, composition_asset));
    auto const world = extract_render_world(opened.document, opened.assets);
    if (world.sections.empty()) {
        throw std::runtime_error("The selected model has no mesh placements.");
    }
    auto const view = frame_bounds(world);
    if (view.near_distance_m != Camera::near_clip || view.far_distance_m != Camera::far_clip) {
        auto camera = *authored_camera(opened.document);
        camera.near_distance_m = view.near_distance_m;
        camera.far_distance_m = view.far_distance_m;
        camera.inherit_clipping = false;
        validate_camera_clip(camera);
        opened.document.set<CameraComponent>(opened.document.active_camera, camera);
    }
    set_world_view(opened.document, opened.document.active_camera, view);
    return opened;
}

std::vector<renderer::FrameOptions> capture_frames(const CaptureOptions& options, const scene::RenderSettings& settings) {
    using namespace renderer;
    if (options.viewport_outputs &&
        (!options.technique || options.output || options.path_samples || options.interactive_publication || !options.camera_route.empty()))
        throw std::invalid_argument("--composable-outputs requires a single technique without an output, route or path override.");
    bool const reference = options.path_samples != 0 || options.output == Output::PathReference;
    if (options.path_samples > scene::RenderSettings::max_reference_samples)
        throw std::invalid_argument("The requested Path Reference sample count exceeds the supported accumulation limit.");
    if (options.path_bounces &&
        (!reference || *options.path_bounces == 0U || *options.path_bounces > scene::RenderSettings::max_reference_bounces))
        throw std::invalid_argument("Path bounce overrides require a Path Reference capture and a supported bounce count.");
    if (reference && options.output && options.output != Output::PathReference)
        throw std::invalid_argument("--path-samples conflicts with the selected output.");
    if (reference && options.primary_visibility)
        throw std::invalid_argument("Path Reference owns primary visibility.");
    auto view = settings;
    if (options.primary_visibility)
        view.primary_visibility = *options.primary_visibility;
    if (options.viewport_outputs)
        view.lighting_transport = scene::LightingTransport::Composable;
    auto base = frame_options(view);
    base.intent = settings;
    base.presentation_supported = false;
    if (options.indirect_debug != IndirectDebug::None &&
        (base.path_transport || options.path_samples || options.output != Output::Lighting)) {
        throw std::invalid_argument("Indirect diagnostics require raster lighting.");
    }
    if (options.shadow_receiver && (base.path_transport || options.path_samples || options.output != Output::Lighting ||
                                    !options.technique || *options.technique == Technique::Off ||
                                    options.indirect_debug != IndirectDebug::None || !options.camera_route.empty() || options.all_scenes)) {
        throw std::invalid_argument("Shadow receiver diagnostics require one raster lighting capture.");
    }
    base.shadow_receiver = options.shadow_receiver;
    if (options.debug_light && !options.viewport_outputs && options.output != Output::ShadowVisibility)
        throw std::invalid_argument("--debug-light requires --output shadow-visibility.");
    base.debug_light = options.debug_light.value_or(0U);
    base.indirect_debug = options.indirect_debug;
    base.ambient_occlusion &= options.ambient_occlusion;
    if (options.screen_reflections && !base.has_reflections()) {
        base.specular_indirect = scene::SpecularIndirect::ScreenSpace;
    }
    if (!options.gpu_frustum_culling) {
        base.gpu_frustum_culling = false;
        base.gpu_occlusion_culling = false;
        base.depth_prediction = DepthPrediction::Off;
        base.gpu_shadow_culling = false;
    }
    if (reference) {
        select_frame_output(base, Output::PathReference);
        base.continuous_reference = false;
        if (options.path_samples != 0)
            base.reference_samples = options.path_samples;
        base.reference_bounces = options.path_bounces.value_or(base.reference_bounces);
        return {base};
    }

    std::vector<FrameOptions> frames;
    if (options.viewport_outputs) {
        for (auto output : viewport_outputs) {
            if (output == Output::PathReference)
                continue;
            auto& frame = frames.emplace_back(base);
            frame.technique = *options.technique;
            select_frame_output(frame, output);
        }
        return frames;
    }
    for (unsigned technique = 0; technique < techniques.size(); ++technique) {
        if (options.technique && *options.technique != static_cast<Technique>(technique)) {
            continue;
        }
        for (unsigned index = 0; index < outputs.size(); ++index) {
            const auto output = static_cast<Output>(index);
            // Raw triangle IDs require a triangle-only visibility buffer.
            // Keep general captures valid for mixed scenes.
            if (output == Output::PathReference || (!options.output && (visibility_output(output) || output >= Output::LinearDepth)) ||
                (options.output && *options.output != output)) {
                continue;
            }
            auto& frame = frames.emplace_back(base);
            frame.technique = static_cast<Technique>(technique);
            frame.output = output;
        }
    }
    return frames;
}

namespace {
using namespace renderer;

struct CaptureScene {
    std::filesystem::path path;
    std::filesystem::path artifact_name;
};

std::filesystem::path artifact_stem(const std::filesystem::path& scene, const FrameOptions& frame) {
    auto name = scene.stem().wstring();
    name += L'-';
    if (frame.output != Output::PathReference) {
        name += techniques[static_cast<unsigned>(frame.technique)].file_stem;
        name += L'-';
    }
    name += outputs[static_cast<unsigned>(frame.output)].file_stem;
    return scene.parent_path() / name;
}

bool has_linear_capture(const CaptureOptions& options, Output output) { return output == Output::PathReference || options.linear_capture; }

void check_capture_paths(const CaptureOptions& options, const std::filesystem::path& destination, const std::vector<CaptureScene>& levels) {
    const auto report = options.report_path.empty() ? std::filesystem::path{}
                                                    : std::filesystem::weakly_canonical(std::filesystem::absolute(options.report_path));
    const auto check_distinct = [&](const std::filesystem::path& path) {
        if (report.empty())
            return;
        const auto      candidate = std::filesystem::weakly_canonical(std::filesystem::absolute(path));
        std::error_code error;
        if (CompareStringOrdinal(report.c_str(), -1, candidate.c_str(), -1, TRUE) == CSTR_EQUAL ||
            std::filesystem::equivalent(report, candidate, error)) {
            throw std::invalid_argument("The capture report must use a separate path from the input and image artifacts.");
        }
    };
    check_distinct(options.input);
    if (!options.camera_route.empty()) {
        check_distinct(options.camera_route);
    }
    const auto frames = capture_frames(options, {});
    const auto file_less = [](const std::wstring& left, const std::wstring& right) {
        return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_LESS_THAN;
    };
    std::set<std::wstring, decltype(file_less)> names(file_less);
    for (const auto& level : levels) {
        check_distinct(level.path);
        for (const auto& frame : frames) {
            const auto stem = artifact_stem(level.artifact_name, frame);
            if (!names.insert(stem.native()).second) {
                throw std::invalid_argument("Two Scenes in this capture would write the same image file.");
            }
            auto display = destination / stem;
            display += L".png";
            check_distinct(display);
            if (has_linear_capture(options, frame.output)) {
                auto linear = destination / stem;
                linear += options.viewport_outputs && frame.output == Output::SurfaceId ? L".u64" : L".pfm";
                check_distinct(linear);
            }
        }
    }
}

void print_scene_report(std::wostream& out, const std::filesystem::path& source, const SceneReport& scene) {
    constexpr double mib = 1024.0 * 1024.0;
    out << source.filename().wstring() << L" | " << scene.uploads.meshes_in_use << L" resident meshes, " << scene.entities << L" entities";
    if (auto const& local = scene.gpu_memory.local) {
        out << std::format(L", local memory {:.1f}/{:.1f} MiB", static_cast<double>(local->current.usage_bytes) / mib,
                           static_cast<double>(local->current.budget_bytes) / mib);
    }
    out << L'\n';
    const auto& staging = scene.staging;
    out << std::format(L"Upload staging | {:.1f} MiB copied, {:.1f} MiB reusable, "
                       L"{} arena allocations, {} reuses, {} transient allocations, {} retired resources pending\n",
                       staging.staged_bytes / mib, staging.reusable_capacity_bytes / mib, staging.reusable_allocations, staging.reuses,
                       staging.transient_allocations, staging.deferred_resources);
}

void print_frame_report(std::wostream& out, const FrameReport& frame, bool timings) {
    if (frame.samples_per_pixel) {
        out << frame.display.stem().wstring() << L" | " << *frame.samples_per_pixel << L" samples/pixel\n";
        return;
    }
    out << frame.display.filename().wstring();
    if (timings) {
        out << L" | GPU ms: ";
        for (unsigned index = 0; index < stages.size(); ++index) {
            out << std::format(L"{}{} {:.3f}", index == 0 ? L"" : L", ", stages[index].label, frame.timings.milliseconds[index]);
        }
    }
    out << L'\n';
}

using CameraPose = std::array<float, 5>;

std::vector<std::optional<CameraPose>> read_route(CaptureOptions const& options) {
    if (options.camera_route.empty()) {
        return {};
    }
    if (options.report_path.empty() || !options.technique || options.output != Output::Lighting || options.path_samples != 0) {
        throw std::invalid_argument("Camera routes require --capture-report, --technique and --output lighting.");
    }
    try {
        std::ifstream input(options.camera_route, std::ios::binary);
        if (!input) {
            throw std::invalid_argument("File could not be opened.");
        }
        auto const poses = nlohmann::json::parse(input);
        if (!poses.is_array() || poses.empty() || poses.size() > 4096) {
            throw std::invalid_argument("Expected an array of 1 to 4096 camera poses.");
        }
        std::vector<std::optional<CameraPose>> route;
        route.reserve(poses.size());
        // Null poses retain each scene's own camera. Explicit coordinates
        // only have meaning in a single scene's world space.
        bool const stationary = poses.front().is_null();
        if (options.all_scenes && !stationary)
            throw std::invalid_argument("Multi-scene camera routes require null poses.");
        for (auto const& pose : poses) {
            if (pose.is_null() != stationary)
                throw std::invalid_argument("Cannot mix null and explicit camera poses.");
            if (stationary) {
                route.emplace_back();
                continue;
            }
            if (!pose.is_array() || pose.size() != 5 ||
                !std::ranges::all_of(pose, [](nlohmann::json const& v) { return v.is_number() && std::isfinite(v.get<float>()); })) {
                throw std::invalid_argument(std::format("Expected [x_m,y_m,z_m,yaw_rad,pitch_rad] at pose {}.", route.size()));
            }
            route.push_back(pose.get<CameraPose>());
        }
        return route;
    } catch (std::exception const& error) {
        throw std::invalid_argument(std::format("Cannot read camera route '{}': {}", options.camera_route.string(), error.what()));
    }
}

RouteSample draw_route_frame(Renderer& renderer, scene::Camera const& camera, FrameOptions const& frame) {
    auto const begin = std::chrono::steady_clock::now();
    renderer.draw(camera, frame, frame_uses_path_transport(frame) ? FrameExecution::WaitSingle : FrameExecution::Wait);
    auto const elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin);
    auto const completed = renderer.latest_completed_frame();
    if (!completed || completed->frame_id != renderer.last_recorded_frame_id() || completed->status != diagnostics::Status::Valid) {
        throw std::runtime_error("Camera route draw did not produce a completed lighting frame.");
    }
    CaptureRefinement::require_available(completed->plan);
    auto const& terrain = renderer.terrain_lods();
    auto        lod = renderer.mesh_lods();
    lod.paging = completed->workload.detail_pages;
    auto const&                  counters = completed->ray_counters;
    std::optional<std::uint64_t> queries;
    if (counters.instrumented && counters.status == diagnostics::Status::Valid && !counters.overflow)
        queries = std::uint64_t{counters.values[0]} + counters.values[1];
    return {.pixel_samples = completed->workload.pixel_samples,
            .ray_instrumented = counters.instrumented,
            .ray_queries = queries,
            .geometry_updates = completed->geometry_updates,
            .frame_id = completed->frame_id,
            .submission_id = completed->submission_id,
            .settings_identity = completed->render_settings_identity,
            .path_phase = completed->path_phase,
            .path_phase_count = completed->path_phase_count,
            .adapter_luid_low = completed->adapter_luid_low,
            .adapter_luid_high = completed->adapter_luid_high,
            .draw_wait_ms = elapsed.count(),
            .cpu_record_ms = static_cast<double>(completed->record_end_ns - completed->record_begin_ns) / 1e6,
            .gpu_ms = completed->scene_gpu_ms(),
            .terrain_chunks = terrain.chunks,
            .terrain_triangles = terrain.rendered_triangles,
            .mesh_lod = lod,
            .displacement = renderer.mesh_displacement(),
            .submissions = completed->workload.submissions,
            .detailed_gpu = completed->detailed_gpu,
            .details_truncated = completed->details_truncated,
            .gpu_details = completed->gpu_details,
            .geometry_intervals = completed->geometry_intervals};
}

FrameReport capture_frame(Renderer& renderer, const scene::Camera& camera, scene::EntityId camera_entity, FrameOptions frame,
                          const std::filesystem::path& stem, const CaptureOptions& options) {
    const bool                 reference = frame_uses_path_transport(frame);
    auto const                 requested_rate = frame.reference_samples_per_frame;
    auto const                 requested_phase_target = frame.path_phase_target_ms;
    std::optional<RouteSample> sample;
    if (!options.camera_route.empty()) {
        sample = draw_route_frame(renderer, camera, frame);
    } else {
        CaptureRefinement refinement(frame);
        do {
            renderer.draw(camera, refinement.options());
            if (options.viewport_outputs && !renderer.frame_plan().available())
                break;
        } while (!refinement.complete(renderer));
    }

    FrameReport report{
        .plan = renderer.frame_plan(),
        .timings = renderer.timings(),
        .samples_per_pixel = reference ? std::optional{renderer.path_samples()} : std::nullopt,
        .requested_path_samples_per_frame = reference ? std::optional{requested_rate} : std::nullopt,
        .requested_phase_target_ms = requested_phase_target,
        .display = stem,
        .camera = camera,
        .upscaling = renderer.upscaling_status(),
        .camera_entity = camera_entity,
        .route_sample = sample,
        .pages = renderer.mesh_lods().paging,
        .material_mips = renderer.material_mips(),
    };
    if (auto const completed = renderer.latest_completed_frame();
        completed && completed->frame_id == renderer.last_recorded_frame_id() && completed->status == diagnostics::Status::Valid) {
        report.plan.indirect = completed->plan.indirect;
        if (completed->plan.integrates_paths()) {
            report.path_sample_begin = completed->path_sample_begin;
        }
        report.ray_atlas_update = completed->workload.uploads.ray_atlas_update;
        report.ray_pose_atlas_update = completed->workload.uploads.ray_pose_atlas_update;
    }
    // Route samples carry aggregate traffic and publication counters. Snapshot
    // the complete mesh layout only with the endpoint image to avoid a copy
    // proportional to the entire ray scene on every camera step.
    if (!stem.empty() && includes(report.plan.published, FrameProduct::RayScene) && frame_needs_ray_scene(frame)) {
        report.ray_meshes = renderer.ray_mesh_layouts();
    }
    if (frame.shadow_receiver) {
        report.shadow_receiver = renderer.shadow_receiver(*frame.shadow_receiver);
        if (!report.shadow_receiver) {
            throw std::runtime_error("No matching completed shadow receiver diagnostic.");
        }
    }
    if (options.geometry_trace)
        report.geometry_trace = renderer.capture_geometry_trace();
    auto const uploads = renderer.mesh_page_uploads();
    report.page_uploads.assign(uploads.begin(), uploads.end());
    auto const shadow_schedule = renderer.local_shadow_schedule();
    report.shadow_requests.assign(shadow_schedule.begin(), shadow_schedule.end());
    if (stem.empty()) {
        return report;
    }
    // Route measurements cover one viewport update. Finish a partial
    // endpoint outside the timed interval so readback has a full sample.
    if (sample && reference && !renderer.path_samples()) {
        for (unsigned i = 1; i < sample->path_phase_count && !renderer.path_samples(); ++i)
            renderer.draw(camera, frame, FrameExecution::WaitSingle);
        if (!renderer.path_samples())
            throw std::runtime_error("Path endpoint did not finish its sampling sequence.");
        report.samples_per_pixel = renderer.path_samples();
    }
    if (options.viewport_outputs && !report.plan.available()) {
        report.display.clear();
        return report;
    }
    report.display += L".png";
    platform::write_png(report.display, options.width, options.height, renderer.capture());
    if (has_linear_capture(options, frame.output)) {
        if (options.viewport_outputs && frame.output == Output::SurfaceId) {
            auto const ids = renderer.capture_surface_ids();
            static_assert(sizeof(scene::EntityId) == 8);
            report.entity_ids = stem;
            report.entity_ids += L".u64";
            std::ofstream file;
            file.exceptions(std::ios::badbit | std::ios::failbit);
            file.open(report.entity_ids, std::ios::binary);
            file.write(reinterpret_cast<char const*>(ids.pixels.data()),
                       static_cast<std::streamsize>(ids.pixels.size() * sizeof(scene::EntityId)));
            file.close();
            return report;
        }
        report.linear = stem;
        report.linear += L".pfm";
        platform::write_pfm(report.linear, renderer.capture_linear(frame.output));
    }
    return report;
}
} // namespace

CaptureReport capture_batch(const CaptureOptions& options, const std::filesystem::path& assets, std::wostream* progress) {
    if (options.input.empty() || options.capture_directory.empty() || options.width == 0 || options.height == 0) {
        throw std::invalid_argument("Capture requires an input, a directory, and nonzero dimensions.");
    }
    const auto                destination = std::filesystem::absolute(options.capture_directory).lexically_normal();
    const auto&               input = options.input;
    std::vector<CaptureScene> levels;
    if (scene::is_native_project(input)) {
        const scene::NativeProject project(input);
        if (options.all_scenes) {
            for (const auto& level : project.scenes()) {
                levels.push_back({level.path, level.path.lexically_relative(project.path().parent_path())});
            }
        } else {
            levels.push_back({project.startup_scene(), input.filename()});
        }
    } else {
        if (options.all_scenes)
            throw std::invalid_argument("Capturing all Scenes requires a .tproject input.");
        levels.push_back({input, input.filename()});
    }
    if (levels.empty())
        throw std::invalid_argument("The project has no levels to capture.");
    auto const route = read_route(options);
    if (options.interactive_publication && (route.empty() || !options.publish_ray_scene))
        throw std::invalid_argument("Interactive publication requires a camera route and normal resource admission.");
    if (options.benchmark_sun && route.empty())
        throw std::invalid_argument("Benchmark sun requires a camera route.");
    check_capture_paths(options, destination, levels);

    std::optional<graphics::Device> graphics;
    std::optional<Renderer>         renderer;
    std::filesystem::create_directories(destination);
    CaptureReport batch{
        .width = options.width, .height = options.height, .camera_route = !route.empty(), .benchmark_sun = options.benchmark_sun};
    batch.scenes.reserve(levels.size());
    for (const auto& level : levels) {
        const auto opened = assets::is_model_source(level.path) ? open_source_model(level.path) : scene::open_scene(level.path);
        // Keep GPU validation state local to each level, as in a standalone validation run.
        if (!graphics || options.validation) {
            renderer.reset();
            graphics.emplace(options.validation);
        }
        if (!renderer || renderer->ray_geometry_mode() != opened.render_settings.ray_geometry_mode ||
            renderer->ray_build() != opened.render_settings.ray_build()) {
            renderer.reset();
            renderer.emplace(*graphics, assets, nullptr, RendererLifetime::WaitForIdle, opened.render_settings.ray_geometry_mode,
                             opened.render_settings.ray_build());
            renderer->resize(options.width, options.height);
        }
        auto world = scene::extract_render_world(opened.document, opened.assets, nullptr, nullptr,
                                                 {.entity = options.camera_entity, .clipping = opened.render_settings.camera_clipping()});
        if (options.frame_bounds && world.sections.empty())
            throw std::invalid_argument("Bounds framing needs a scene with mesh placements.");
        if (options.frame_bounds || (!route.empty() && !route.front() && !world.camera_entity && !world.sections.empty())) {
            world.camera = frame_bounds(world);
            world.camera_entity = 0;
        }
        auto camera = world.camera;
        if (options.benchmark_sun) {
            // A controlled lighting fixture for assets without an authored rig.
            // Replace the extracted light list without editing the Scene.
            world.lights.clear();
            auto& sun = world.lights.emplace_back();
            sun.entity = 1;
            sun.kind = scene::LightKind::Directional;
            sun.properties.direction = {-.36F, .48F, -.8F};
            sun.properties.intensity = 5.F;
            sun.properties.shadows = true;
        }
        const auto camera_entity = world.camera_entity;
        const auto frames = capture_frames(options, opened.render_settings);
        if (options.geometry_trace && (options.report_path.empty() || !route.empty() || frames.size() != 1 || options.timings ||
                                       options.viewport_outputs || !frames.front().visibility_buffer() || frames.front().depth_only))
            throw std::invalid_argument(
                "Geometry tracing requires one raster visibility output with a capture report, without timings or a route.");
        if (!route.empty() && (frames.size() != 1 || frames.front().output == Output::PathReference ||
                               (frame_uses_path_transport(frames.front()) && !options.interactive_publication))) {
            throw std::invalid_argument("Camera routes require composable lighting or interactive path transport.");
        }
        auto const start = std::chrono::steady_clock::now();
        auto const uploads = options.interactive_publication
                                 ? renderer->set_interactive_world(std::move(world), frames.front())
                                 : renderer->set_capture_world(std::move(world), frames, options.publish_ray_scene);
        auto const publication = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start);
        renderer->reset_surface_history();
        SceneReport report{
            .path = std::filesystem::absolute(level.path).lexically_normal(),
            .entities = opened.document.size(),
            .uploads = uploads,
            .gpu_memory = graphics->gpu_memory_snapshot(),
            .staging = graphics->upload_staging_stats(),
            .interactive_publication = options.interactive_publication,
            .publication_ms = publication.count(),
            .pending_at_publication = renderer->mesh_lods().paging.pending_sources,
        };
        if (progress && options.timings) {
            print_scene_report(*progress, level.path, report);
        }

        std::filesystem::create_directories(destination / level.artifact_name.parent_path());
        for (const auto& frame : frames) {
            auto const count = route.empty() ? 1U : route.size();
            report.captures.reserve(count);
            for (std::size_t i = 0; i < count; ++i) {
                if (!route.empty() && route[i]) {
                    if (i != 0 && route[i] != route[i - 1]) {
                        renderer->camera_moved();
                    }
                    auto const [x, y, z, yaw, pitch] = *route[i];
                    camera.position = {x, y, z};
                    camera.yaw = yaw;
                    camera.pitch = pitch;
                }
                // Read back only after the final draw so captures don't interrupt the route.
                std::filesystem::path stem;
                if (i + 1 == count) {
                    stem = destination / artifact_stem(level.artifact_name, frame);
                }
                report.captures.emplace_back(capture_frame(*renderer, camera, camera_entity, frame, stem, options));
            }
            if (progress) {
                print_frame_report(*progress, report.captures.back(), options.timings);
            }
        }
        report.gpu_memory = graphics->gpu_memory_snapshot();
        report.footprints = renderer->footprints();
        batch.scenes.push_back(std::move(report));
    }
    return batch;
}

} // namespace tajs::capture
