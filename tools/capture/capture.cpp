#include "tools/capture/capture.h"
#include "tools/capture/source_model.h"

#include "engine/assets/native_import.h"

#include "engine/platform/png.h"
#include "engine/renderer/frame/renderer.h"
#include "engine/scene/render_world.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <ostream>
#include <set>
#include <stdexcept>
#include <utility>

namespace tajs::capture {
scene::OpenedLevel open_source_model(std::filesystem::path const& source) {
    using namespace scene;
    using namespace DirectX;
    OpenedLevel opened{.document = create_default_level(), .assets = {}};
    auto const  composition_asset = assets::import_model_composition(opened.assets, source, assets::load_model_source(source));
    auto const& composition = *opened.assets.find(composition_asset)->get<assets::CompositionAsset>();
    static_cast<void>(instantiate_composition(opened.document, composition, opened.assets));
    auto const world = extract_render_world(opened.document, opened.assets);
    if (world.sections.empty()) {
        throw std::runtime_error("The selected model has no mesh placements.");
    }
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
    auto       camera = *authored_camera(opened.document);
    XMFLOAT3   position{};
    XMStoreFloat3(&position, center + camera_offset * static_cast<float>(distance));
    if (distance < 0.25 || far_distance > Camera::far_clip) {
        camera.near_distance_m = static_cast<float>(std::max(static_cast<double>(std::numeric_limits<float>::min()), distance * 0.001));
        camera.far_distance_m = static_cast<float>(far_distance);
        validate_camera_clip(camera);
        opened.document.set<CameraComponent>(opened.document.active_camera, camera);
    }
    XMFLOAT3 direction{};
    XMStoreFloat3(&direction, -camera_offset);
    Camera const view{
        .position = position, .yaw = std::atan2(direction.x, direction.z), .pitch = std::asin(std::clamp(direction.y, -1.0F, 1.0F))};
    set_world_view(opened.document, opened.document.active_camera, view);
    return opened;
}

namespace {
using namespace renderer;

struct CaptureLevel {
    std::filesystem::path path;
    std::filesystem::path artifact_name;
};

std::vector<FrameOptions> capture_frames(const CaptureOptions& options, const scene::RenderSettings& settings) {
    auto base = frame_options(settings);
    base.ambient_occlusion &= options.ambient_occlusion;
    base.screen_reflections |= options.screen_reflections;
    base.gpu_frustum_culling &= options.gpu_frustum_culling;
    if (options.path_samples != 0) {
        base.output = Output::PathReference;
        base.reference_samples = options.path_samples;
        base.reference_bounces = options.path_bounces.value_or(base.reference_bounces);
        return {base};
    }

    std::vector<FrameOptions> frames;
    for (unsigned technique = 0; technique < techniques.size(); ++technique) {
        if (options.technique && *options.technique != static_cast<Technique>(technique)) {
            continue;
        }
        for (unsigned index = 0; index < outputs.size(); ++index) {
            const auto output = static_cast<Output>(index);
            if (output == Output::PathReference || (options.output && *options.output != output)) {
                continue;
            }
            auto& frame = frames.emplace_back(base);
            frame.technique = static_cast<Technique>(technique);
            frame.output = output;
        }
    }
    return frames;
}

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

bool has_linear_capture(const CaptureOptions& options, Output output) {
    return output == Output::PathReference || (options.linear_capture && output == Output::Lighting);
}

void check_capture_paths(const CaptureOptions& options, const std::filesystem::path& destination, const std::vector<CaptureLevel>& levels) {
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
                throw std::invalid_argument("Two levels in this capture would write the same image file.");
            }
            auto display = destination / stem;
            display += L".png";
            check_distinct(display);
            if (has_linear_capture(options, frame.output)) {
                auto linear = destination / stem;
                linear += L".pfm";
                check_distinct(linear);
            }
        }
    }
}

void print_scene_report(std::wostream& out, const std::filesystem::path& source, const SceneReport& scene) {
    constexpr double mib = 1024.0 * 1024.0;
    out << source.filename().wstring() << L" | " << scene.uploads.meshes_in_use << L" resident meshes, " << scene.entities << L" entities";
    if (scene.local_memory) {
        out << std::format(L", local memory {:.1f}/{:.1f} MiB", static_cast<double>(scene.local_memory->usage_bytes) / mib,
                           static_cast<double>(scene.local_memory->budget_bytes) / mib);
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

FrameReport capture_frame(Renderer& renderer, const scene::Camera& camera, FrameOptions frame, const std::filesystem::path& stem,
                          const CaptureOptions& options) {
    const bool reference = frame_uses_path_transport(frame);
    // A headless capture has no presentation cadence to fill with idle frames.
    auto const requested_rate = frame.reference_samples_per_frame;
    if (reference) {
        frame.reference_samples_per_frame = std::max(1.F, requested_rate);
    }
    frame.continuous_reference = false;
    unsigned accumulated = 0;
    for (;;) {
        renderer.draw(camera, frame);
        if (!renderer.frame_plan().available()) {
            throw std::runtime_error(reference ? "The path reference requires a published ray scene."
                                               : "The selected output requires a published ray scene.");
        }
        auto const samples = renderer.path_samples();
        auto const target = renderer.frame_plan().effective.reference_samples;
        if (!reference || samples == target) {
            break;
        }
        if (samples > target || samples <= accumulated) {
            throw std::runtime_error(
                std::format("Path capture did not advance toward its {} SPP target ({} before, {} after).", target, accumulated, samples));
        }
        accumulated = samples;
    }
    while (renderer.probes_pending() != 0U || (!reference && frame.output == Output::Lighting &&
                                               (frame.temporal_antialiasing || frame.fsr_quality != 0U) && renderer.temporal_pending())) {
        renderer.draw(camera, frame);
    }

    FrameReport report{
        .plan = renderer.frame_plan(),
        .timings = renderer.timings(),
        .samples_per_pixel = reference ? std::optional{renderer.path_samples()} : std::nullopt,
        .requested_path_samples_per_frame = reference ? std::optional{requested_rate} : std::nullopt,
        .display = stem,
        .camera = camera,
        .upscaling = renderer.upscaling_status(),
    };
    report.display += L".png";
    platform::write_png(report.display, options.width, options.height, renderer.capture());
    if (has_linear_capture(options, frame.output)) {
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
    if (options.path_samples > scene::RenderSettings::max_path_samples) {
        throw std::invalid_argument("The requested Path Reference sample count exceeds the supported accumulation limit.");
    }
    if (options.path_bounces && (options.path_samples == 0U || *options.path_bounces == 0U ||
                                 *options.path_bounces > scene::RenderSettings::max_reference_bounces)) {
        throw std::invalid_argument("Path bounce overrides require a Path Reference capture and a supported bounce count.");
    }
    const auto                destination = std::filesystem::absolute(options.capture_directory).lexically_normal();
    const auto&               input = options.input;
    std::vector<CaptureLevel> levels;
    if (scene::is_native_project(input)) {
        const scene::NativeProject project(input);
        if (options.all_levels) {
            for (const auto& level : project.levels()) {
                levels.push_back({level.path, level.path.lexically_relative(project.levels_directory())});
            }
        } else {
            levels.push_back({project.startup_level(), input.filename()});
        }
    } else {
        if (options.all_levels)
            throw std::invalid_argument("Capturing all levels requires a .tproject input.");
        levels.push_back({input, input.filename()});
    }
    if (levels.empty())
        throw std::invalid_argument("The project has no levels to capture.");
    check_capture_paths(options, destination, levels);

    std::optional<graphics::Device> graphics;
    std::optional<Renderer>         renderer;
    std::filesystem::create_directories(destination);
    CaptureReport batch{.width = options.width, .height = options.height};
    batch.scenes.reserve(levels.size());
    for (const auto& level : levels) {
        const auto opened = assets::is_model_source(level.path) ? open_source_model(level.path) : scene::open_level(level.path);
        // Keep GPU validation state local to each level, as in a standalone validation run.
        if (!graphics || options.validation) {
            renderer.reset();
            graphics.emplace(options.warp, options.validation);
        }
        if (!renderer || renderer->descriptor_binding() != opened.render_settings.descriptor_binding) {
            renderer.reset();
            renderer.emplace(*graphics, assets, nullptr, opened.render_settings.descriptor_binding);
            renderer->resize(options.width, options.height);
        }
        auto       world = scene::extract_render_world(opened.document, opened.assets);
        const auto camera = world.camera;
        const auto frames = capture_frames(options, opened.render_settings);
        const auto uploads =
            renderer->set_world(std::move(world), options.publish_ray_scene && std::ranges::any_of(frames, frame_needs_ray_scene));
        renderer->reset_surface_history();
        SceneReport report{
            .path = std::filesystem::absolute(level.path).lexically_normal(),
            .entities = opened.document.size(),
            .uploads = uploads,
            .local_memory = graphics->video_memory_budget(),
            .staging = graphics->upload_staging_stats(),
        };
        if (progress && options.timings) {
            print_scene_report(*progress, level.path, report);
        }

        std::filesystem::create_directories(destination / level.artifact_name.parent_path());
        for (const auto& frame : frames) {
            const auto& captured = report.captures.emplace_back(
                capture_frame(*renderer, camera, frame, destination / artifact_stem(level.artifact_name, frame), options));
            if (progress) {
                print_frame_report(*progress, captured, options.timings);
            }
        }
        batch.scenes.push_back(std::move(report));
    }
    return batch;
}

} // namespace tajs::capture
