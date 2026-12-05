#include "tools/capture/capture.h"
#include "engine/scene/native_project.h"

#include "engine/platform/png.h"
#include "engine/renderer/frame/renderer.h"
#include "engine/scene/components.h"

#include <algorithm>
#include <format>
#include <ostream>
#include <set>
#include <stdexcept>

namespace tajs::capture {
namespace {
using namespace renderer;

std::vector<FrameOptions> capture_frames(const CaptureOptions &options, const scene::RenderSettings &settings) {
    auto base = frame_options(settings);
    base.ambient_occlusion &= options.ambient_occlusion;
    base.screen_reflections |= options.screen_reflections;
    base.gpu_frustum_culling &= options.gpu_frustum_culling;
    if (options.path_samples != 0) {
        base.output = Output::PathReference;
        base.reference_samples = options.path_samples;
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
            auto &frame = frames.emplace_back(base);
            frame.technique = static_cast<Technique>(technique);
            frame.output = output;
        }
    }
    return frames;
}

std::wstring artifact_stem(const std::filesystem::path &scene, const FrameOptions &frame) {
    auto name = scene.stem().wstring();
    name += L'-';
    if (frame.output != Output::PathReference) {
        name += techniques[static_cast<unsigned>(frame.technique)].file_stem;
        name += L'-';
    }
    name += outputs[static_cast<unsigned>(frame.output)].file_stem;
    return name;
}

bool has_linear_capture(const CaptureOptions &options, Output output) {
    return output == Output::PathReference || (options.linear_capture && output == Output::Lighting);
}

void check_report_paths(const CaptureOptions &options, const std::filesystem::path &destination,
                        const std::filesystem::path &input, const std::vector<std::filesystem::path> &scenes) {
    if (options.report_path.empty()) {
        return;
    }
    const auto report = std::filesystem::weakly_canonical(std::filesystem::absolute(options.report_path));
    const auto check_distinct = [&](const std::filesystem::path &path) {
        const auto candidate = std::filesystem::weakly_canonical(std::filesystem::absolute(path));
        std::error_code error;
        if (CompareStringOrdinal(report.c_str(), -1, candidate.c_str(), -1, TRUE) == CSTR_EQUAL ||
            std::filesystem::equivalent(report, candidate, error)) {
            throw std::invalid_argument("The capture report must use a separate path from the input and image artifacts.");
        }
    };
    check_distinct(input);
    const auto frames = capture_frames(options, {});
    const auto file_less = [](const std::wstring &left, const std::wstring &right) {
        return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_LESS_THAN;
    };
    std::set<std::wstring, decltype(file_less)> names(file_less);
    for (const auto &path : scenes) {
        check_distinct(path);
        for (const auto &frame : frames) {
            const auto name = artifact_stem(options.scene.empty() ? path : input, frame);
            if (!names.insert(name).second) {
                throw std::invalid_argument("Two scenes in this capture would write the same image file.");
            }
            check_distinct(destination / (name + L".png"));
            if (has_linear_capture(options, frame.output)) {
                check_distinct(destination / (name + L".pfm"));
            }
        }
    }
}

void print_scene_report(std::wostream &out, const std::filesystem::path &source, const SceneReport &scene) {
    constexpr double mib = 1024.0 * 1024.0;
    out << source.filename().wstring() << L" | " << scene.uploads.meshes_in_use << L" resident meshes, "
        << scene.entities << L" entities";
    if (scene.local_memory) {
        out << std::format(L", local memory {:.1f}/{:.1f} MiB", static_cast<double>(scene.local_memory->usage_bytes) / mib,
                           static_cast<double>(scene.local_memory->budget_bytes) / mib);
    }
    out << L'\n';
    const auto &staging = scene.staging;
    out << std::format(L"Upload staging | {:.1f} MiB copied, {:.1f} MiB reusable, "
                       L"{} arena allocations, {} reuses, {} transient allocations, {} retired resources pending\n",
                       staging.staged_bytes / mib, staging.reusable_capacity_bytes / mib, staging.reusable_allocations,
                       staging.reuses, staging.transient_allocations, staging.deferred_resources);
}

void print_frame_report(std::wostream &out, const FrameReport &frame, bool timings) {
    if (frame.samples_per_pixel) {
        out << frame.display.stem().wstring() << L" | " << *frame.samples_per_pixel << L" samples/pixel\n";
        return;
    }
    out << frame.display.filename().wstring();
    if (timings) {
        const auto &[culling, shadow, surfaces, visibility, occlusion, probes, lighting, reflections, materials,
                     reference, reconstruction, preview] = frame.timings.milliseconds;
        out << std::format(L" | GPU ms: culling {:.3f}, shadow {:.3f}, surfaces {:.3f}, visibility {:.3f}, AO {:.3f}, probes {:.3f}, "
                           L"lighting {:.3f}, reflections {:.3f}, materials {:.3f}, reference {:.3f}, temporal {:.3f}, preview {:.3f}",
                           culling, shadow, surfaces, visibility, occlusion, probes, lighting, reflections, materials,
                           reference, reconstruction, preview);
    }
    out << L'\n';
}

FrameReport capture_frame(Renderer &renderer, const scene::SceneDocument &scene, FrameOptions frame,
                          const std::filesystem::path &stem, const CaptureOptions &options) {
    const auto camera = scene::evaluate_scene_camera(scene);
    const bool reference = frame.output == Output::PathReference;
    const auto frame_count = reference ? frame.reference_samples : 1U;
    for (unsigned index = 0; index < frame_count; ++index) {
        renderer.draw(camera, frame);
        if (!renderer.frame_plan().available()) {
            throw std::runtime_error(reference ? "The path reference requires a published ray scene." :
                                                "The selected output requires a published ray scene.");
        }
    }
    while (frame.output == Output::Lighting && frame.temporal_antialiasing && renderer.temporal_pending()) {
        renderer.draw(camera, frame);
    }

    FrameReport report{
        .plan = renderer.frame_plan(),
        .timings = renderer.timings(),
        .samples_per_pixel = reference ? std::optional{renderer.path_samples()} : std::nullopt,
        .display = stem,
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

CaptureReport capture_batch(const CaptureOptions &options, const std::filesystem::path &assets, std::wostream *progress) {
    if (options.capture_directory.empty() || options.width == 0 || options.height == 0) {
        throw std::invalid_argument("Capture requires a directory and nonzero dimensions.");
    }
    const auto destination = std::filesystem::absolute(options.capture_directory).lexically_normal();
    const auto input = options.scene.empty() ? assets / L"Lab" / L"Lab.tproject" : options.scene;
    std::vector<std::filesystem::path> scenes;
    std::optional<assets::AssetDatabase> database;
    if (scene::is_native_project(input)) {
        const scene::NativeProject project(input);
        if (options.scene.empty()) {
            for (const auto &level : project.levels()) scenes.push_back(level.path);
        } else {
            scenes = {project.startup_level()};
        }
    } else if (scene::is_project(input)) {
        auto project = scene::read_project(input);
        if (!project.native_database.empty()) database.emplace(assets::load_asset_database(project.native_database));
        scenes = options.scene.empty() ? std::move(project.scenes) : std::vector{std::move(project.startup_scene)};
    } else {
        scenes = {input};
    }
    check_report_paths(options, destination, input, scenes);

    graphics::Device graphics(nullptr, options.warp, options.validation);
    Renderer renderer(graphics, assets);
    renderer.resize(options.width, options.height);
    std::filesystem::create_directories(destination);
    CaptureReport batch{.width = options.width, .height = options.height};
    batch.scenes.reserve(scenes.size());
    for (const auto &path : scenes) {
        const auto &source = options.scene.empty() ? path : input;
        const auto scene = database ? scene::read_scene(path, *database) : scene::read_scene(path);
        const auto frames = capture_frames(options, scene.render_settings);
        const auto uploads = renderer.set_scene(scene, options.publish_ray_scene &&
                                                        std::ranges::any_of(frames, frame_needs_ray_scene));
        renderer.reset_surface_history();
        SceneReport report{
            .path = std::filesystem::absolute(path).lexically_normal(),
            .entities = scene.objects.size(),
            .uploads = uploads,
            .local_memory = graphics.video_memory_budget(),
            .staging = graphics.upload_staging_stats(),
        };
        if (progress && options.timings) {
            print_scene_report(*progress, source, report);
        }

        for (const auto &frame : frames) {
            const auto &captured = report.captures.emplace_back(
                capture_frame(renderer, scene, frame, destination / artifact_stem(source, frame), options));
            if (progress) {
                print_frame_report(*progress, captured, options.timings);
            }
        }
        batch.scenes.push_back(std::move(report));
    }
    return batch;
}

} // namespace tajs::capture
