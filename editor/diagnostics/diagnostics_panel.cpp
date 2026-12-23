#include "engine/renderer/geometry/mesh_lod.h"
#include "engine/renderer/geometry/geometry_inventory.h"
#include "engine/renderer/frame/settings_report.h"
#include "engine/renderer/indirect/probe_updates.h"
#include "editor/workspace_internal.h"
#include "editor/diagnostics/viewport_gpa.h"
#include "editor/diagnostics/viewport_timeline.h"

#include "editor/scene_tools.h"
#include "engine/graphics/diagnostics/options.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <array>
#include <format>
#include <initializer_list>
#include <map>
#include <set>

namespace tajs::editor {
namespace {
using namespace tajs::diagnostics;
struct Readout {
    std::wstring name;
    std::wstring value;
    bool         heading = false;
    bool         warning = false;
    double       bar_begin = 0;
    double       bar_size = 0;
    std::string  group{};
    unsigned     indent = 0;
};
using Readouts = std::vector<Readout>;

std::wstring bytes(std::uint64_t value) { return std::format(L"{:.2f} MiB", static_cast<double>(value) / (1024.0 * 1024.0)); }
std::wstring yes(bool value) { return value ? L"On" : L"Off"; }
std::wstring elapsed(double value) { return std::format(L"{:.3f} ms", value); }
void heading(Readouts& rows, std::wstring name, std::wstring detail = {}) { rows.push_back({std::move(name), std::move(detail), true}); }
void row(Readouts& rows, std::wstring name, std::wstring value, bool warning = false) {
    rows.push_back({std::move(name), std::move(value), false, warning});
}
bool matches_frame(FrameSummary const& frame, DiagnosticsView const& state) {
    return (!state.host_filter || frame.host_id == *state.host_filter) && (!state.view_filter || frame.view_id == *state.view_filter);
}
FrameSummary const* last_frame(Snapshot const* snapshot, FrameKind kind, DiagnosticsView const& state) {
    if (snapshot) {
        for (auto frame = snapshot->frames.rbegin(); frame != snapshot->frames.rend(); ++frame) {
            if (frame->kind == kind && frame->status == Status::Valid && (kind == FrameKind::Editor || matches_frame(*frame, state))) {
                return &*frame;
            }
        }
    }
    return nullptr;
}
std::wstring frame_name(FrameKind kind) {
    switch (kind) {
        case FrameKind::Editor:
            return L"CPU update";
        case FrameKind::Scene:
            return L"Scene";
        case FrameKind::Composition:
            return L"Composition";
        case FrameKind::Present:
            return L"Present call";
        case FrameKind::Display:
            return L"Observed display";
    }
    return L"Frame";
}
std::wstring age(std::uint64_t end, std::uint64_t frequency, unsigned stale_ms) {
    if (end == 0 || frequency == 0) {
        return L"Not sampled";
    }
    LARGE_INTEGER current{};
    QueryPerformanceCounter(&current);
    auto const milliseconds =
        current.QuadPart >= static_cast<LONGLONG>(end)
            ? 1000.0 * static_cast<double>(static_cast<std::uint64_t>(current.QuadPart) - end) / static_cast<double>(frequency)
            : 0.0;
    return std::format(L"{:.0f} ms old{}", milliseconds, milliseconds > stale_ms ? L" · stale" : L"");
}
void selected_frame_rows(Readouts& rows, renderer::CompletedRenderFrame const& frame) {
    heading(rows, L"Selected completed render", std::format(L"Renderer {} / frame {}", frame.renderer_id, frame.frame_id));
    row(rows, L"Owner at recording",
        std::format(L"Host {} · view {} · update {}", frame.context.host_id, frame.context.view_id, frame.context.update_id));
    row(rows, L"Submission",
        std::format(L"Recording {} · submission {} · fence {}", frame.recording_id, frame.submission_id, frame.fence_value));
    row(rows, L"Configuration",
        std::format(L"Project {} · settings {} · scene {}", frame.context.project_generation, frame.context.settings_revision,
                    frame.scene_revision));
    if (frame.viewport_seconds > 0)
        row(rows, L"Viewport cadence",
            std::format(L"{:.1f} FPS · {:.2f} ms (smoothed)", 1. / frame.viewport_seconds, frame.viewport_seconds * 1000.));
    row(rows, L"Resolution",
        std::format(L"Render {} × {} · display {} × {}", frame.render_width, frame.render_height, frame.display_width,
                    frame.display_height));
    row(rows, L"Path sample batch",
        std::format(L"Start {} · generated {} · accumulated {}", frame.path_sample_begin, frame.path_samples_generated,
                    frame.path_samples_total));
    if (frame.plan.integrates_paths()) {
        auto const& request = frame.plan.requested;
        auto const& actual = frame.plan.effective;
        auto const& configured = request.path_budget;
        auto const& limits = actual.path_budget;
        using Settings = scene::RenderSettings;
        row(rows, L"Path presentation",
            actual.path_complete_updates ? L"Complete samples"
                                         : (actual.path_progressive_preview ? L"Progressive preview" : L"Full-detail tiles"));
        row(rows, L"Path depth",
            std::format(L"{} requested · {} effective · {} shader limit", request.reference_bounces, actual.reference_bounces,
                        Settings::max_path_bounces));
        row(rows, L"Scattering slots / pixel",
            std::format(L"{} requested · {} effective · {} limit{}", configured.scattering_slots, limits.scattering_slots,
                        Settings::max_path_scattering_slots,
                        configured.scattering_slots < actual.reference_bounces ? L" · one path minimum" : L""));
        row(rows, L"Submission slots",
            std::format(L"{} requested · {} effective · {} storage limit", configured.submission_slots, limits.submission_slots,
                        Settings::max_path_slots));
        if (frame.path_controller_slots) {
            auto const reason = frame.path_bounce_budget > frame.path_light_slots       ? L"one pixel minimum"
                                : frame.path_light_slots < frame.path_controller_slots  ? L"light weighting"
                                : frame.path_controller_slots < limits.submission_slots ? L"GPU timing"
                                                                                        : L"submission limit";
            row(rows, L"Budget applied", std::format(L"{} slots · {}", frame.path_bounce_budget, reason));
            row(rows, L"Light weighting",
                std::format(L"{}× requested · {}× exhaustive · {} slots/path · {} slot ceiling", configured.light_weight,
                            limits.light_weight, frame.path_work_per_ray, frame.path_light_slots));
        }
        if (auto const target = actual.path_phase_target_ms; target > 0) {
            row(rows, L"Timing target", std::format(L"{} requested · {} ms effective · 0.1–50 ms", request.path_phase_target_ms, target));
            row(rows, L"Adaptive floor",
                std::format(L"{} requested · {} effective · {} controller slots{}", configured.minimum_slots, limits.minimum_slots,
                            frame.path_controller_slots,
                            configured.minimum_slots > limits.submission_slots ? L" · submission limit" : L""));
            row(rows, L"Timing dead band",
                std::format(L"±{:.1f}% requested · {:.3g}–{:.3g} target / measured", 100.F * configured.dead_band, 1.F - limits.dead_band,
                            1.F + limits.dead_band));
            row(rows, L"Budget adjustment",
                std::format(L"{}–{}× requested · {}–{}× effective", configured.shrink_limit, configured.growth_limit, limits.shrink_limit,
                            limits.growth_limit));
            row(rows, L"Interactive work",
                std::format(L"Target {} ms · {} bounce slots · {}", target, frame.path_bounce_budget,
                            frame.path_timing_frame ? std::format(L"timing from frame {}", frame.path_timing_frame)
                                                    : L"waiting for timing"));
        } else if (frame.path_bounce_budget) {
            row(rows, L"Interactive work", std::format(L"Fixed · {} bounce slots per submission", frame.path_bounce_budget));
        }
        if (frame.path_phase_count > 1U) {
            row(rows,
                actual.path_complete_updates                        ? L"Sample submissions"
                : frame.plan.executes(renderer::Stage::PathResolve) ? L"Path preview"
                                                                    : L"Path tiles",
                std::format(L"Phase {} of {} · {} pixel samples", frame.path_phase + 1U, frame.path_phase_count,
                            frame.workload.pixel_samples));
            if (actual.path_complete_updates)
                row(rows, L"GPU timing scope",
                    frame.display_batch ? L"Scene total across submissions · detail for final submission"
                                        : L"One submission within the update");
        }
        auto const requested = frame.plan.requested.reference_samples_per_frame;
        auto const effective = frame.plan.effective.reference_samples_per_frame;
        row(rows, L"Accumulation",
            frame.plan.effective.continuous_reference ? L"Continuous"
                                                      : std::format(L"Target {} SPP", frame.plan.effective.reference_samples));
        auto const rate_limit = std::min(Settings::max_path_samples_per_frame, limits.scattering_slots / actual.reference_bounces);
        auto const rate_reason = requested > rate_limit
                                     ? (rate_limit < Settings::max_path_samples_per_frame ? L" · scattering limit" : L" · shader limit")
                                 : effective < 1.F ? L" · fractional credit"
                                                   : L"";
        row(rows, L"Path sampling rate", std::format(L"{} requested · {} effective SPP/update{}", requested, effective, rate_reason));
        row(rows, L"Sampling range",
            std::format(L"{}–{} SPP/update · {} at current depth", Settings::min_path_samples_per_frame,
                        Settings::max_path_samples_per_frame, rate_limit));
    }
    row(rows, L"Integrator", wide(frame.integrator));
    row(rows, L"Shader variant", wide(frame.shader_variant()));
    row(rows, L"GPU measurement", wide(status_name(frame.gpu.status)));
    row(rows, L"Clock calibration",
        frame.gpu.calibration.valid ? std::format(L"Queue {} · GPU {} Hz · CPU {} Hz · bracket {}–{} ns", frame.gpu.calibration.queue_id,
                                                  frame.gpu.calibration.gpu_frequency, frame.gpu.calibration.cpu_frequency,
                                                  frame.gpu.calibration.collection_begin_ns, frame.gpu.calibration.collection_end_ns)
                                    : L"Not recorded · GPU and CPU timelines are not overlaid");
    auto const& uploads = frame.workload.uploads;
    row(rows, L"Submitted scene",
        std::format(L"{} instances · {} meshes · {} light slots", frame.workload.instances, uploads.meshes_in_use, frame.workload.lights));
    row(rows, L"Last scene upload",
        std::format(L"{} meshes · {} textures · {} instance bytes", uploads.mesh_uploads, uploads.texture_uploads, uploads.instance_bytes));
    row(rows, L"Surface history written", std::format(L"{} bytes", frame.workload.surface_upload_bytes));
    if (uploads.culling_patch_bytes)
        row(rows, L"Culling bounds updated", std::format(L"{} bytes", uploads.culling_patch_bytes));
    if (uploads.ray_blas_pending || uploads.ray_atlas_pending || uploads.ray_atlas_meshes ||
        renderer::frame_needs_ray_scene(frame.plan.requested)) {
        auto const& options = frame.plan.effective;
        auto const& build = options.ray_build;
        heading(rows, L"Software rays",
                uploads.ray_atlas_pending  ? L"Packing ray geometry"
                : uploads.ray_blas_pending ? L"Waiting for complete geometry"
                                           : L"Last scene publication");
        row(rows, L"Mesh BVHs",
            std::format(L"{} · {} · {}", wide(scene::ray_build_labels.at(static_cast<unsigned>(build.build))),
                        wide(scene::ray_traversal_labels.at(static_cast<unsigned>(build.traversal))),
                        build.asynchronous ? L"Background" : L"Synchronous"));
        if (frame.plan.requested.ray_build.gpu_binary) {
            if (!scene::supports_gpu_build(build.traversal)) {
                row(rows, L"GPU node build", L"Inactive · requires Binary or BVH8", true);
            } else if (uploads.ray_atlas_meshes) {
                row(rows, L"GPU node build",
                    std::format(L"{} GPU meshes · {} refit · {} CPU fallback", uploads.ray_gpu_meshes, uploads.ray_gpu_refit_meshes,
                                uploads.ray_gpu_fallback_meshes),
                    uploads.ray_gpu_fallback_meshes != 0U);
                row(rows, L"BVH preparation",
                    std::format(L"{} dispatches · {} B topology · {} B nodes · {} B scratch", uploads.ray_gpu_dispatches,
                                uploads.ray_gpu_topology_bytes, uploads.ray_node_upload_bytes, uploads.ray_gpu_scratch_bytes));
            }
        }
        row(rows, L"Primary ray geometry",
            uploads.ray_atlas_update.indexed_triangles ? L"Shared indexed draw streams"
            : build.split_triangles                    ? L"Separate triangle buffers"
                                                       : L"Interleaved triangles",
            build.split_triangles != frame.plan.requested.ray_build.split_triangles);
        auto const requested = frame.plan.requested.ray_geometry_mode;
        auto const effective = options.ray_geometry_mode;
        auto const label = wide(scene::ray_geometry_labels.at(static_cast<unsigned>(effective)));
        row(rows, L"Animated geometry",
            requested == effective
                ? label
                : std::format(L"{} requested · {} effective", wide(scene::ray_geometry_labels.at(static_cast<unsigned>(requested))), label),
            requested != effective);
        row(rows, L"Mesh updates",
            std::format(L"{} built ({} background) · {} refit · {} pending", uploads.ray_blas_builds, uploads.ray_blas_background,
                        uploads.ray_blas_refits, uploads.ray_blas_pending));
        if (uploads.ray_atlas_background) {
            row(rows, L"Atlas preparation", L"Packed in background");
        }
        if (uploads.ray_atlas_meshes) {
            auto const update = uploads.ray_tlas_quality_rebuilt ? L"Cost threshold reached"
                                : uploads.ray_tlas_rebuilt       ? L"Rebuilt"
                                : uploads.ray_tlas_refitted      ? L"Refit"
                                                                 : L"Reused";
            row(rows, L"Instance hierarchy",
                std::format(L"{} · {}", wide(scene::ray_build_labels.at(static_cast<unsigned>(build.instance_build))), update));
            row(rows, L"Bound atlas meshes",
                std::format(L"{} selected layout · {} single leaf · {} binary fallback",
                            uploads.ray_atlas_meshes - uploads.ray_atlas_single_leaves - uploads.ray_atlas_binary_fallbacks,
                            uploads.ray_atlas_single_leaves, uploads.ray_atlas_binary_fallbacks));
            row(rows, L"Atlas data",
                std::format(L"{} nodes · {} triangles", bytes(uploads.ray_atlas_node_bytes), bytes(uploads.ray_atlas_triangle_bytes)));
            row(rows, L"CPU triangle metadata",
                std::format(L"{} BLAS order · {} atlas offsets", bytes(uploads.ray_blas_triangle_order_bytes),
                            bytes(uploads.ray_atlas_triangle_directory_bytes)));
        }
    }
}
std::wstring scene_time(renderer::CompletedRenderFrame const& frame) {
    if (auto total = frame.scene_gpu_ms())
        return elapsed(*total);
    if (frame.status != Status::Valid)
        return wide(status_name(frame.status));
    return frame.gpu.status == Status::Valid ? L"Incomplete timing" : wide(status_name(frame.gpu.status));
}

std::wstring_view stage_label(renderer::CompletedRenderFrame const& frame, std::size_t index) {
    auto const stage = static_cast<renderer::Stage>(index);
    if (stage == renderer::Stage::Reference)
        return frame.plan.effective.output == renderer::Output::PathReference ? L"Path Reference" : L"Path Transport";
    if (stage == renderer::Stage::Occlusion)
        return frame.plan.effective.ray_ambient_occlusion ? L"Ray AO" : L"Screen-space AO";
    if (stage == renderer::Stage::Visibility && frame.plan.passes[index].required) {
        auto const technique = frame.plan.effective.technique;
        if (renderer::resolves_map_visibility(frame.plan.effective))
            return frame.plan.availability.has_nontriangles ? L"Sun shadow resolve + native tail" : L"Sun shadow resolve (triangle IDs)";
        return technique == renderer::Technique::Off                          ? L"Visibility clear"
               : renderer::traces_shadows(technique)                          ? L"Sun shadow rays"
               : renderer::uses_primary_visibility_pass(frame.plan.effective) ? L"Sun shadow lookup"
                                                                              : L"Sun shadows (geometry replay)";
    }
    if (stage == renderer::Stage::DepthPrepass && frame.plan.passes[index].required && frame.plan.effective.visibility_buffer())
        return L"Raster depth and triangle IDs";
    if (stage == renderer::Stage::Surface && frame.plan.passes[index].required) {
        return frame.plan.effective.software_primary()    ? L"Software ray surfaces"
               : frame.plan.effective.visibility_buffer() ? L"Visibility buffer guides"
                                                          : L"Raster surfaces";
    }
    return renderer::stages[index].label;
}

using renderer::Stage;
struct StageGroup {
    char const*                  key;
    wchar_t const*               label;
    std::initializer_list<Stage> stages;
};
// Scene timestamps partition one direct list. A group can be discontinuous,
// so sum the measured children rather than taking the span of the endpoints.
constexpr StageGroup groups[]{
    {"primary", L"Camera visibility", {Stage::Culling, Stage::DepthPrepass, Stage::DepthPyramid, Stage::OcclusionCulling, Stage::Surface}},
    {"shadows", L"Shadow work", {Stage::ShadowCulling, Stage::Shadow, Stage::LocalShadows, Stage::Visibility, Stage::LocalShadowMask}},
    {"environment", L"Environment", {Stage::Atmosphere, Stage::Sky}},
    {"shading", L"Material and lighting", {Stage::ReceiverLights, Stage::MaterialResolve, Stage::Lighting, Stage::Materials}},
    {"indirect", L"Ambient and indirect", {Stage::Occlusion, Stage::Probes, Stage::Reflections}},
    {"path", L"Path integration", {Stage::Reference, Stage::PathResolve, Stage::Denoise}},
    {"composition", L"Composition and layers", {Stage::Composition, Stage::ViewLayers}},
    {"display",
     L"Reconstruction and display",
     {Stage::Reconstruction, Stage::Upscaling, Stage::PresentationInputs, Stage::EyeAdaptation, Stage::Preview}},
};
static_assert([] {
    std::array<unsigned, renderer::stages.size()> owners{};
    for (auto const& group : groups)
        for (auto stage : group.stages)
            ++owners[static_cast<unsigned>(stage)];
    return std::ranges::all_of(owners, [](auto count) { return count == 1; });
}());

struct GroupTime {
    double ms = 0;
    bool   required = false, executed = false, missing = false;
};
GroupTime group_time(renderer::CompletedRenderFrame const& frame, StageGroup const& group) {
    GroupTime total;
    for (auto stage : group.stages) {
        auto const  index = static_cast<unsigned>(stage);
        auto const& pass = frame.plan.passes[index];
        total.required |= pass.required;
        if (!pass.execute)
            continue;
        total.executed = true;
        if (!frame.timings.available[index])
            total.missing = true;
        else
            total.ms += frame.timings.milliseconds[index];
    }
    return total;
}

void gpu_history(Readouts& rows, DiagnosticsView const& state, renderer::CompletedRenderFrame const& selected) {
    // Stay on the selected renderer and view. Camera motion and scene edits
    // are part of the workload. Stop at a change in resolution or settings.
    std::vector<double>                                      scenes;
    std::array<std::vector<double>, renderer::stages.size()> stages;
    std::array<std::vector<double>, std::size(groups)>       totals;
    for (auto i = state.history().rbegin(); i != state.history().rend() && scenes.size() < 120U; ++i) {
        auto const& frame = **i;
        if (state.gpa && state.gpa->instrumented(frame.recording_id))
            continue;
        if (frame.renderer_id != selected.renderer_id || frame.context.host_id != selected.context.host_id ||
            frame.context.view_id != selected.context.view_id || frame.completion_sequence > selected.completion_sequence)
            continue;
        if (frame.context.project_generation != selected.context.project_generation ||
            frame.render_settings_identity != selected.render_settings_identity || frame.render_width != selected.render_width ||
            frame.render_height != selected.render_height || frame.display_width != selected.display_width ||
            frame.display_height != selected.display_height || frame.stage_shaders != selected.stage_shaders ||
            frame.path_kernels != selected.path_kernels || frame.detailed_gpu != selected.detailed_gpu ||
            frame.details_truncated != selected.details_truncated ||
            frame.ray_counters.instrumented != selected.ray_counters.instrumented ||
            frame.workload.submission_counters != selected.workload.submission_counters)
            break;
        auto const time = frame.scene_gpu_ms();
        if (!time)
            continue;
        scenes.push_back(*time);
        // Aggregate before computing percentiles. Cached frames contribute
        // zero to a required group, while per-stage samples count executions.
        for (std::size_t g = 0; g < std::size(groups); ++g) {
            auto const total = group_time(frame, groups[g]);
            if (total.required && !total.missing)
                totals[g].push_back(total.ms);
        }
        for (std::size_t index = 0; index < stages.size(); ++index) {
            if (frame.plan.passes[index].execute && frame.timings.available[index])
                stages[index].push_back(frame.timings.milliseconds[index]);
        }
    }
    if (scenes.size() < 2)
        return;
    heading(rows, selected.detailed_gpu ? L"GPU history (detailed)" : L"GPU history",
            std::format(L"{} frames · same view, settings and size", scenes.size()));
    auto append = [&rows](std::wstring name, std::vector<double> samples) {
        auto const d = diagnostics::distribution(std::move(samples));
        row(rows, std::move(name),
            d.tails_sufficient ? std::format(L"p50 {:.3f} · p95 {:.3f} · p99 {:.3f} ms · n={}", d.median, d.p95, d.p99, d.count)
                               : std::format(L"p50 {:.3f} · max {:.3f} ms · n={}", d.median, d.maximum, d.count));
    };
    append(L"Scene elapsed", std::move(scenes));
    for (std::size_t g = 0; g < std::size(groups); ++g) {
        auto const& group = groups[g];
        bool const  has_children =
            std::ranges::any_of(group.stages, [&](auto stage) { return !stages[static_cast<unsigned>(stage)].empty(); });
        if (totals[g].empty()) {
            if (!has_children)
                continue;
            row(rows, group.label, L"No complete group samples");
        } else
            append(group.label, std::move(totals[g]));
        if (!has_children)
            continue;
        auto const id = std::string("history.") + group.key;
        rows.back().group = id;
        if (state.collapsed_groups.contains(id))
            continue;
        for (auto stage : group.stages) {
            auto const index = static_cast<unsigned>(stage);
            if (stages[index].empty())
                continue;
            append(std::wstring(stage_label(selected, index)), std::move(stages[index]));
            rows.back().indent = 1;
        }
    }
}

// A nested interval is already included in its parent. Keep it separate
// from stage/group accounting, even when timestamps are unavailable.
struct DetailTree {
    std::array<std::vector<unsigned>, renderer::stages.size()> roots;
    std::vector<std::vector<unsigned>>                         children;

    explicit DetailTree(renderer::CompletedRenderFrame const& frame) : children(frame.gpu_details.size()) {
        for (unsigned i = 0; i < frame.gpu_details.size(); ++i) {
            auto const& detail = frame.gpu_details[i];
            if (detail.parent == UINT_MAX)
                roots.at(static_cast<unsigned>(detail.stage)).push_back(i);
            else if (detail.parent < i && frame.gpu_details[detail.parent].stage == detail.stage)
                children[detail.parent].push_back(i);
        }
    }

    void append(Readouts& rows, DiagnosticsView const& state, renderer::CompletedRenderFrame const& frame,
                std::vector<unsigned> const& indices, std::string const& parent, unsigned indent) const {
        // Labels can repeat, and unrelated scopes can disappear between frames.
        std::map<std::string_view, unsigned> occurrences;
        for (auto index : indices) {
            auto const& detail = frame.gpu_details[index];
            row(rows, wide(detail.label), detail.valid ? elapsed(detail.milliseconds) : L"Not recorded", !detail.valid);
            rows.back().indent = indent;
            if (children[index].empty())
                continue;
            auto const id = std::format("{}.{}:{}:{}", parent, detail.label.size(), detail.label, occurrences[detail.label]++);
            rows.back().group = id;
            if (!state.collapsed_groups.contains(id))
                append(rows, state, frame, children[index], id, indent + 1U);
        }
    }
};

void gpu_intervals(Readouts& rows, DiagnosticsView const& state, renderer::CompletedRenderFrame const& frame) {
    auto const total = frame.submission_gpu_ms();
    heading(rows, L"Scene GPU", scene_time(frame));
    if (frame.display_batch)
        row(rows, L"Final submission GPU", total ? elapsed(*total) : L"Unavailable");
    row(rows, L"Primary visibility", std::wstring(renderer::provider_label(frame.plan.primary.effective)));
    row(rows, L"Render size",
        std::format(L"{} × {} · display {} × {}", frame.render_width, frame.render_height, frame.display_width, frame.display_height));
    if (auto const* snapshot = state.snapshot(); snapshot && frame.submission_id) {
        for (auto i = snapshot->events.rbegin(); i != snapshot->events.rend(); ++i) {
            if (i->kind == EventKind::GpuPass && i->related_id == frame.submission_id && i->payload[3] == frame.submission.queue_id &&
                std::string_view(i->label.data()) == "GPU.Submission.Envelope" && i->status == Status::Valid) {
                row(rows, frame.display_batch ? L"Final GPU command list" : L"Whole GPU command list",
                    elapsed(i->value) + (frame.display_batch ? L"" : L" · includes this scene"));
                break;
            }
        }
    }
    bool const counted = std::ranges::any_of(frame.workload.submissions, [](auto const& stage) { return stage.gpu_counts_valid; });
    if (frame.detailed_gpu || counted || frame.ray_counters.instrumented || frame.plan.effective.shadow_receiver ||
        frame.plan.effective.secondary.measure || frame.plan.effective.depth_prediction == renderer::DepthPrediction::Measure) {
        row(rows, L"Instrumented frame", L"Includes diagnostic work", true);
    }
    DetailTree const details(frame);
    if (frame.detailed_gpu) {
        row(rows, L"GPU detail",
            frame.details_truncated ? L"Query limit reached · some intervals omitted" : L"Child times included in parents",
            frame.details_truncated);
    }
    auto const&   work = frame.workload;
    std::uint64_t batches = 0, bindings = 0, direct = 0, indirect = 0;
    for (auto const& stage : work.submissions) {
        batches += stage.batches;
        bindings += stage.bindings;
        direct += stage.direct;
        indirect += stage.indirect;
    }
    if (batches || direct || indirect || counted) {
        row(rows, L"Geometry across passes",
            std::format(L"{} batches · {} bindings · {} direct · {} indirect", batches, bindings, direct, indirect));
        if (indirect || work.submission_counters)
            row(rows, L"GPU submission counters",
                counted                    ? L"Recorded under culling stages"
                : work.submission_counters ? L"Requested · no GPU counts recorded"
                                           : L"Off · enable GPU draw counts to inspect rejection");
    }
    if (frame.plan.executes(renderer::Stage::Lighting)) {
        auto const geometry = work.lighting_triangle_draws + work.lighting_line_draws + work.lighting_point_draws;
        row(rows, L"Lighting draw commands",
            std::format(L"{} geometry ({} indirect) · {} fullscreen", geometry, work.lighting_indirect_draws,
                        work.lighting_fullscreen_draws));
    }
    if (total) {
        // Every stage boundary is stamped, including skipped passes. Keep
        // their intervals separate from missing timestamps on executed work.
        std::uint64_t gap_ticks = 0;
        for (std::size_t i = 0; i < frame.plan.passes.size(); ++i)
            if (!frame.plan.passes[i].execute)
                gap_ticks += frame.gpu.ticks[i + 1] - frame.gpu.ticks[i];
        row(rows, L"Inactive stage intervals", elapsed(1000. * static_cast<double>(gap_ticks) / static_cast<double>(frame.gpu.frequency)));
    }
    heading(rows, frame.display_batch ? L"Final submission stage intervals" : L"Scene stage intervals",
            L"Group totals exclude gaps · bars show position in scene");
    for (auto const& group : groups) {
        auto const timing = group_time(frame, group);
        if (!timing.required)
            continue;
        auto const   id = std::string("intervals.") + group.key;
        auto const   complete = total && !timing.missing;
        std::wstring summary = !timing.executed ? L"Cached / reused"
                               : !complete ? L"Incomplete timing"
                                           : std::format(L"{:.3f} ms · {:.1f}%", timing.ms, *total > 0 ? 100 * timing.ms / *total : 0.);
        rows.push_back({.name = group.label,
                        .value = std::move(summary),
                        .warning = complete && timing.ms > state.settings.gpu_budget_ms,
                        .group = id});
        if (state.collapsed_groups.contains(id))
            continue;
        for (auto stage : group.stages) {
            auto const  index = static_cast<unsigned>(stage);
            auto const& pass = frame.plan.passes[index];
            if (!pass.required)
                continue;
            auto const name = std::wstring(stage_label(frame, index));
            if (!pass.execute || !frame.timings.available[index] || !total) {
                row(rows, name, !pass.execute ? L"Cached / reused" : L"Not recorded");
            } else {
                auto const&  ticks = frame.gpu.ticks;
                auto const   span = static_cast<double>(ticks.back() - ticks.front());
                double const begin = span > 0 ? static_cast<double>(ticks[index] - ticks.front()) / span : 0;
                double const fraction = span > 0 ? static_cast<double>(ticks[index + 1] - ticks[index]) / span : 0;
                auto const   ms = frame.timings.milliseconds[index];
                rows.push_back({name, std::format(L"{:.3f} ms · {:.1f}%", ms, 100.0 * fraction), false, ms > state.settings.gpu_budget_ms,
                                begin, fraction});
            }
            rows.back().indent = 1;
            auto stats = shader_stat_rows(state.shader_stats, frame, stage);
            if (auto shader = frame.stage_shader(stage); !shader.empty())
                stats.insert(stats.begin(),
                             {stage == renderer::Stage::Reference ? L"Compute shader" : L"Pixel shader", wide(std::string(shader))});
            auto const has_geometry =
                std::ranges::any_of(frame.geometry_intervals, [stage](auto const& interval) { return interval.stage == stage; });
            bool const has_paths = stage == renderer::Stage::Reference && !frame.path_bounces.empty();
            if (!details.roots[index].empty() || !stats.empty() || has_geometry || has_paths) {
                auto const stage_id = std::string("detail.") + renderer::stages[index].key;
                rows.back().group = stage_id;
                if (state.collapsed_groups.contains(stage_id))
                    continue;
                for (auto const& [label, value] : stats) {
                    row(rows, label, value);
                    rows.back().indent = 2;
                }
                if (has_paths) {
                    for (unsigned i = 0; i < frame.path_bounces.size(); ++i) {
                        auto const& b = frame.path_bounces[i];
                        if (!b.active)
                            break;
                        row(rows, std::format(L"Bounce {}", i + 1U),
                            std::format(L"{} active / {} slots · {} continued · {} roulette stops", b.active,
                                        b.packets * renderer::path_packet_size, b.continued, b.roulette));
                        rows.back().indent = 2;
                        auto const depth = i + 1U == frame.path_bounces.size() ? b.active - b.misses - b.unlit : 0U;
                        row(rows, L"Other stops",
                            std::format(L"{} missed · {} unlit · {} rejected · {} zero or invalid · {} depth limit", b.misses, b.unlit,
                                        b.rejected, b.invalid_throughput, depth));
                        rows.back().indent = 3;
                    }
                }
                details.append(rows, state, frame, details.roots[index], stage_id, 2U);
                for (auto const& interval : frame.geometry_intervals) {
                    if (interval.stage != stage)
                        continue;
                    bool const shadow = stage == renderer::Stage::Shadow || stage == renderer::Stage::LocalShadows;
                    row(rows, wide(interval.label),
                        std::format(L"{} {} · {} VS invocations", interval.primitives, shadow ? L"triangles" : L"primitives",
                                    interval.vertex_invocations));
                    rows.back().indent = 2;
                    row(rows, L"Pixel shader", std::format(L"{} invocations", interval.pixel_invocations));
                    row(rows, L"Hardware occlusion", std::format(L"{} passing samples", interval.passing_samples));
                    rows.back().indent = 3;
                    row(rows, L"Clipper", std::format(L"{} in · {} out", interval.clip_input, interval.clip_output));
                    rows.back().indent = 3;
                }
            }
            auto const& draws = work.submissions[index];
            if (draws.batches || draws.direct || draws.indirect) {
                row(rows, L"Geometry submission",
                    std::format(L"{} batches · {} bindings · {} direct · {} indirect", draws.batches, draws.bindings, draws.direct,
                                draws.indirect));
                rows.back().indent = 2;
                if (draws.indirect) {
                    row(rows, L"Indirect capacity",
                        std::format(L"{} candidates · {:.1f} per call", draws.candidates,
                                    static_cast<double>(draws.candidates) / static_cast<double>(draws.indirect)));
                    rows.back().indent = 2;
                }
                if (draws.direct_fallbacks) {
                    row(rows, L"Direct fallbacks", std::to_wstring(draws.direct_fallbacks));
                    rows.back().indent = 2;
                }
            }
            if (draws.gpu_counts_valid) {
                row(rows, L"GPU compaction", std::format(L"{} commands · {} rejected", draws.gpu_commands, draws.rejected));
                rows.back().indent = 2;
            }
        }
    }
    if (state.profile.rgp())
        row(rows, L"GPU history", L"Excluded during instrumented RGP session");
    else
        gpu_history(rows, state, frame);
}

// A completed render and the recorder snapshot are published independently.
// End the interval at a recording start covered by both histories. Never
// substitute the next host present for a fresh scene.
void viewport_interval(Readouts& rows, DiagnosticsView const& state) {
    auto const* snapshot = state.snapshot();
    auto const  selected = state.selected_frame();
    if (!selected || !snapshot || !snapshot->clock.frequency)
        return;
    renderer::CompletedRenderFrame const* end = nullptr;
    renderer::CompletedRenderFrame const* start = nullptr;
    auto const&                           history = state.history();
    for (auto it = history.rbegin(); it != history.rend(); ++it) {
        auto const& frame = **it;
        if (frame.completion_sequence > selected->completion_sequence || frame.renderer_id != selected->renderer_id ||
            frame.context.view_id != selected->context.view_id || frame.context.host_id != selected->context.host_id)
            continue;
        if (frame.status != Status::Valid || frame.cpu_clock_domain != snapshot->clock.domain ||
            frame.cpu_frequency != snapshot->clock.frequency || frame.context.cadence_epoch != selected->context.cadence_epoch ||
            frame.context.project_generation != selected->context.project_generation ||
            frame.render_settings_identity != selected->render_settings_identity)
            break;
        if (frame.record_begin_ticks > snapshot->captured_at)
            continue;
        if (!end) {
            end = &frame;
            continue;
        }
        start = &frame;
        break;
    }
    if (!start || start->viewport_begin_ticks() >= end->viewport_begin_ticks() || start->frame_id >= end->frame_id) {
        row(rows, L"Viewport frame interval", L"Waiting for two comparable renders");
        return;
    }
    auto const first = start->viewport_begin_ticks();
    auto const last = end->viewport_begin_ticks();
    auto       ms = [&](Tick ticks) { return 1000. * static_cast<double>(ticks) / static_cast<double>(snapshot->clock.frequency); };
    row(rows, L"Viewport frame interval", std::format(L"{:.3f} ms · frames {} → {}", ms(last - first), start->frame_id, end->frame_id));
    rows.back().group = "viewport.interval";
    if (state.collapsed_groups.contains("viewport.interval"))
        return;
    auto const children = rows.size();

    using Spans = std::vector<std::pair<Tick, Tick>>;
    Spans coverage;
    auto  add = [&](Tick begin, Tick finish) {
        auto a = std::max(begin, first), b = std::min(finish, last);
        if (b <= a)
            return Tick{};
        coverage.emplace_back(a, b);
        return b - a;
    };
    auto covered = [](Spans& spans) {
        std::ranges::sort(spans);
        Tick total = 0, cursor = 0;
        for (auto [a, b] : spans)
            if (b > cursor) {
                total += b - std::max(cursor, a);
                cursor = b;
            }
        return total;
    };
    auto const record = add(start->record_begin_ticks, start->record_end_ticks);
    row(rows, start->display_batch ? L"Final submission CPU recording" : L"Scene CPU recording", elapsed(ms(record)));
    row(rows, L"Scene GPU (overlaps CPU)", scene_time(*start));
    unsigned     fresh = 0, reused = 0;
    Tick         present = 0, composition = 0;
    std::set<Id> calls;
    for (auto const& frame : snapshot->frames) {
        if (frame.status != Status::Valid || frame.host_id != start->context.host_id || frame.view_id != start->context.view_id ||
            frame.renderer_id != start->renderer_id || frame.project_generation != start->context.project_generation ||
            frame.begin < first || frame.begin >= last || frame.generated || !frame.scene_image_id)
            continue;
        if (frame.kind == FrameKind::Composition)
            composition += add(frame.begin, frame.end);
        if (frame.kind != FrameKind::Present)
            continue;
        present += add(frame.begin, frame.end);
        calls.insert(frame.id);
        if (frame.reused_image)
            ++reused;
        else
            ++fresh;
    }
    constexpr std::array wait_names{"Editor recording worker wait", "Editor GPU readiness wait", "Editor presentation readiness wait",
                                    "Editor frame-limit pacing", "Editor idle event wait"};
    std::array<Spans, wait_names.size()> waits;
    Spans                                all_waits;
    std::uint64_t                        generated = 0;
    for (auto const& event : snapshot->events) {
        if (event.clock_domain != snapshot->clock.domain || event.status != Status::Valid || event.boundary_truncated)
            continue;
        auto const label = std::string_view(event.label.data());
        if (event.kind == EventKind::Presentation && label == "Frame generation outputs" && calls.contains(event.related_id))
            generated += event.payload[3];
        if (event.kind != EventKind::CpuWait || event.end <= first || event.begin >= last)
            continue;
        auto const found = std::ranges::find(wait_names, label);
        if (found == wait_names.end() || !add(event.begin, event.end))
            continue;
        waits[static_cast<std::size_t>(found - wait_names.begin())].push_back(coverage.back());
        all_waits.push_back(coverage.back());
    }
    row(rows, L"Present calls", std::format(L"{} fresh · {} reused · {} generated outputs", fresh, reused, generated));
    row(rows, L"UI composition CPU", elapsed(ms(composition)));
    row(rows, L"Present CPU", elapsed(ms(present)));
    row(rows, L"Editor waits", std::format(L"{:.3f} ms · process-wide, can overlap recording", ms(covered(all_waits))));
    for (std::size_t i = 0; i < waits.size(); ++i)
        if (!waits[i].empty())
            row(rows, wide(wait_names[i]), elapsed(ms(covered(waits[i]))));
    row(rows, L"Outside above CPU intervals", elapsed(ms(last - first - covered(coverage))));
    auto const& stats = snapshot->statistics;
    if (!snapshot->settings.cpu_scopes || !snapshot->settings.enabled || stats.event_queue_overflows || stats.frame_queue_overflows ||
        stats.contention_drops || (stats.events_overwritten && (snapshot->events.empty() || snapshot->events.front().begin > first)) ||
        (stats.frames_overwritten && (snapshot->frames.empty() || snapshot->frames.front().begin > first))) {
        row(rows, L"Partial recorder data", L"Missing intervals can understate counts and costs", true);
    }
    for (auto i = children; i < rows.size(); ++i)
        rows[i].indent = 1;
}

void overview(Readouts& rows, DiagnosticsView const& state) {
    auto const* snapshot = state.snapshot();
    heading(rows, L"Live measurements", state.frozen ? L"Analysis selection frozen; collection continues" : L"Recent bounded history");
    auto const* update = last_frame(snapshot, FrameKind::Editor, state);
    row(rows, L"CPU editor update", update ? elapsed(update->cpu_elapsed_ms) : L"Not recorded",
        update && update->cpu_elapsed_ms > state.settings.cpu_budget_ms);
    auto const* present = last_frame(snapshot, FrameKind::Present, state);
    row(rows, L"Present API call CPU", present ? elapsed(present->cpu_elapsed_ms) : L"Not recorded");
    auto const frame = state.selected_frame();
    row(rows, L"Completed scene GPU", frame ? scene_time(*frame) : L"Pending",
        frame && frame->scene_gpu_ms().value_or(0.0) > state.settings.gpu_budget_ms);
    viewport_interval(rows, state);
    row(rows, L"Observed display cadence", L"Not recorded · Present return is a CPU boundary");
    row(rows, L"Tracy", !tracy_compiled() ? L"Not compiled" : tracy_connected() ? L"Connected" : L"Available · waiting for a client");
    if (snapshot) {
        auto const& stats = snapshot->statistics;
        row(rows, L"Retained native history",
            std::format(L"{} events · {} frame summaries", snapshot->events.size(), snapshot->frames.size()));
        row(rows, L"Retention and drops",
            std::format(L"{} overwritten events · {} overwritten frames · {} queue overflows", stats.events_overwritten,
                        stats.frames_overwritten, stats.event_queue_overflows + stats.frame_queue_overflows),
            stats.event_queue_overflows != 0 || stats.frame_queue_overflows != 0 || stats.contention_drops != 0);
        row(rows, L"Staging capacity",
            std::format(L"{} events · {} frame summaries", stats.event_staging_capacity, stats.frame_staging_capacity));
        row(rows, L"Recorder publication overhead",
            std::format(L"{} calls · {:.3f} ms total · {:.3f} ms max", stats.observer_calls, milliseconds(0, stats.observer_ticks),
                        milliseconds(0, stats.observer_max_ticks)));
    }
    if (frame) {
        selected_frame_rows(rows, *frame);
    }
    heading(rows, L"Budgets", L"Annotations; rendering quality is unchanged");
    row(rows, L"CPU / scene GPU", elapsed(state.settings.cpu_budget_ms) + L" / " + elapsed(state.settings.gpu_budget_ms));
}
void cpu_rows(Readouts& rows, DiagnosticsView const& state) {
    struct Aggregate {
        unsigned count = 0;
        double   total = 0;
        double   maximum = 0;
    };
    std::map<std::uint64_t, std::vector<diagnostics::Event const*>> threads;
    if (auto const* snapshot = state.snapshot()) {
        for (auto const& event : snapshot->events) {
            if ((event.kind == EventKind::CpuSpan || event.kind == EventKind::CpuWait) && event.status == Status::Valid &&
                event.end >= event.begin)
                threads[event.thread].push_back(&event);
        }
    }
    if (auto const frame = state.selected_frame()) {
        heading(rows, L"Viewport CPU", std::format(L"View {} · frame {}", frame->context.view_id, frame->frame_id));
        row(rows, frame->display_batch ? L"Final submission recording" : L"Scene recording",
            frame->status == Status::Valid && frame->record_end_ns >= frame->record_begin_ns
                ? elapsed(static_cast<double>(frame->record_end_ns - frame->record_begin_ns) / 1e6)
                : L"Not recorded");
        if (frame->viewport_seconds > 0)
            row(rows, L"Frame interval (smoothed)", elapsed(1000. * frame->viewport_seconds));
    }
    heading(rows, L"Native CPU phases", L"Process-wide · includes waits and overlapping scopes");
    for (auto& [thread, events] : threads) {
        // Recorder order is completion order. Count overlapping and nested
        // spans only once per thread. Concurrent threads have no shared sum.
        std::ranges::sort(events, {}, &diagnostics::Event::begin);
        std::map<std::string, Aggregate> scopes;
        Tick                             end = 0, wait_end = 0;
        double                           covered = 0, waited = 0;
        for (auto const* event : events) {
            covered += milliseconds(std::max(end, event->begin), event->end);
            end = std::max(end, event->end);
            if (event->kind == EventKind::CpuWait) {
                waited += milliseconds(std::max(wait_end, event->begin), event->end);
                wait_end = std::max(wait_end, event->end);
            }
            auto&      value = scopes[event->label.data()];
            auto const duration = milliseconds(event->begin, event->end);
            ++value.count;
            value.total += duration;
            value.maximum = std::max(value.maximum, duration);
        }
        auto const id = std::format("thread.{}", thread);
        rows.push_back({.name = std::format(L"Thread {}", thread),
                        .value = std::format(L"{:.3f} ms covered · {:.3f} ms waiting · {} calls", covered, waited, events.size()),
                        .group = id});
        if (state.collapsed_groups.contains(id))
            continue;
        std::vector<std::pair<std::string, Aggregate>> ordered(scopes.begin(), scopes.end());
        std::ranges::sort(ordered, [](auto const& a, auto const& b) { return a.second.total > b.second.total; });
        for (auto const& [name, value] : ordered) {
            row(rows, wide(name),
                std::format(L"{} calls · mean {:.3f} ms · max {:.3f} ms · total {:.3f} ms", value.count, value.total / value.count,
                            value.maximum, value.total));
            rows.back().indent = 1;
        }
    }
    if (threads.empty()) {
        row(rows, L"CPU scopes", L"No completed scopes in the retained selection");
    }
    row(rows, L"Active / ready / blocked CPU", L"Requires OS scheduler evidence; not inferred from elapsed scopes");
    row(rows, L"Detailed zones, stacks and locks",
        tracy_compiled() ? L"Connect Tracy for an explicit detailed recording" : L"Tracy backend is not compiled");
}
void viewport_tracks(Readouts& rows, DiagnosticsView const& state) {
    auto const frame = state.selected_frame();
    auto const tracks = viewport_timeline(state);
    if (!tracks || !frame) {
        heading(rows, L"Viewport CPU / GPU", L"Select a completed scene with calibrated GPU timestamps");
        return;
    }
    auto const window = tracks->window(state.timeline_zoom, state.timeline_window);
    heading(rows, L"Viewport CPU / GPU",
            std::format(L"{:.3f} to {:.3f} ms from recording start · {}×", window.begin, window.end, state.timeline_zoom));
    auto const lane = [&](std::wstring name, TimelineSpan span) {
        double const begin = std::clamp(span.begin, window.begin, window.end);
        double const end = std::clamp(span.end, window.begin, window.end);
        if (end <= begin)
            return;
        rows.push_back({std::move(name), std::format(L"{:.3f} ms · {:+.3f} to {:+.3f}", span.duration(), span.begin, span.end), false,
                        false, (begin - window.begin) / window.duration(), (end - begin) / window.duration()});
    };
    if (tracks->previous_list)
        lane(L"Prior GPU list", *tracks->previous_list);
    if (tracks->previous_scene)
        lane(L"Prior GPU scene", *tracks->previous_scene);
    lane(L"CPU recording", tracks->record);
    lane(L"CPU submit bracket", tracks->submit);
    if (tracks->present)
        lane(L"CPU Present", *tracks->present);
    if (tracks->list)
        lane(L"GPU command list", *tracks->list);
    lane(L"GPU scene", tracks->scene);
    if (tracks->previous_scene) {
        auto const overlap = [&](TimelineSpan cpu) {
            auto const& prior = *tracks->previous_scene;
            return elapsed(std::max(0., std::min(cpu.end, prior.end) - std::max(cpu.begin, prior.begin)));
        };
        row(rows, L"CPU during prior scene",
            std::format(L"Record {} · submit bracket {}", overlap(tracks->record), overlap(tracks->submit)));
    }
    if (tracks->list) {
        row(rows, L"Submit return to GPU start", std::format(L"{:+.3f} ms · estimated", tracks->list->begin - tracks->submit.end));
        if (tracks->previous_list && tracks->previous_list->end <= tracks->list->begin)
            row(rows, L"Between viewport lists", elapsed(tracks->list->begin - tracks->previous_list->end) + L" · may include other work");
    } else {
        row(rows, L"GPU list bounds", L"No matching queue envelope in snapshot");
    }
    heading(rows, L"GPU passes", L"Same time scale · full durations shown for visible spans");
    for (std::size_t i = 0; i < renderer::stages.size(); ++i) {
        if (!frame->plan.passes[i].execute || !frame->timings.available[i])
            continue;
        auto const at = [&](std::size_t j) {
            return tracks->scene.begin +
                   1000. * static_cast<double>(frame->gpu.ticks[j] - frame->gpu.ticks.front()) / static_cast<double>(frame->gpu.frequency);
        };
        lane(std::wstring(stage_label(*frame, i)), {at(i), at(i + 1)});
    }
    auto const* snapshot = state.snapshot();
    if (snapshot && snapshot->clock.domain == frame->cpu_clock_domain && snapshot->clock.frequency == frame->cpu_frequency) {
        auto const at = [&](Tick t) {
            auto const origin = frame->record_begin_ticks;
            return (t >= origin ? static_cast<double>(t - origin) : -static_cast<double>(origin - t)) * 1000. /
                   static_cast<double>(frame->cpu_frequency);
        };
        unsigned shown = 0;
        for (auto const& event : snapshot->events) {
            if (event.kind != EventKind::CpuWait || event.status != Status::Valid || event.clock_domain != frame->cpu_clock_domain ||
                event.end <= event.begin || at(event.end) <= window.begin || at(event.begin) >= window.end)
                continue;
            if (!shown)
                heading(rows, L"CPU waits", L"Process-wide · may overlap viewport recording");
            if (shown++ == 16) {
                row(rows, L"More CPU waits", L"Zoom in for shorter intervals");
                break;
            }
            lane(wide(event.label.data()), {at(event.begin), at(event.end)});
        }
    }
}
void timeline(Readouts& rows, DiagnosticsView const& state, bool startup) {
    if (!startup)
        viewport_tracks(rows, state);
    auto const* snapshot = state.snapshot();
    heading(rows, startup ? L"Startup and transitions" : L"Coarse CPU timeline",
            L"CPU clock domain; GPU intervals remain separate unless calibrated");
    if (!snapshot) {
        row(rows, L"History", L"Waiting for a recorder snapshot");
        return;
    }
    auto const window_ticks =
        static_cast<Tick>(static_cast<long double>(state.settings.graph_window_ms) * snapshot->clock.frequency / 1000.L);
    Tick                                   begin = snapshot->captured_at > window_ticks ? snapshot->captured_at - window_ticks : 0;
    std::vector<diagnostics::Event const*> events;
    for (auto const& event : snapshot->events) {
        if (startup ? event.category == Category::Startup : event.end >= begin) {
            if (event.kind != EventKind::Counter) {
                events.push_back(&event);
            }
        }
    }
    if (events.empty()) {
        row(rows, L"History",
            startup ? L"No retained startup events · history may have expired or collection was disabled"
                    : L"No events in the selected window");
        return;
    }
    std::ranges::sort(events, {}, [](diagnostics::Event const* event) { return event->begin; });
    if (startup) {
        begin = events.front()->begin;
    }
    Tick const   end = startup ? std::max(events.back()->end, events.back()->begin + 1U) : snapshot->captured_at;
    double const span = static_cast<double>(std::max<Tick>(1, end - begin));
    if (events.size() > 200) {
        row(rows, L"Visible rows", L"Newest 200 events; export preserves the retained raw series");
        events.erase(events.begin(), events.end() - 200);
    }
    for (auto const* event : events) {
        double const position = static_cast<double>(event->begin >= begin ? event->begin - begin : 0) / span;
        double const duration = static_cast<double>(event->end >= event->begin ? event->end - event->begin : 0) / span;
        rows.push_back({wide(event->label.data()),
                        std::format(L"{} · {:.3f} ms · thread {} · flow {}", wide(status_name(event->status)),
                                    milliseconds(event->begin, event->end), event->thread, event->related_id),
                        false, event->status == Status::Error || event->status == Status::Dropped, position, duration});
    }
}
void gpu_rows(Readouts& rows, DiagnosticsView const& state) {
    auto const frame = state.selected_frame();
    if (!frame) {
        heading(rows, L"GPU stages", L"Waiting for a completed render frame");
        return;
    }
    gpu_intervals(rows, state, *frame);
    selected_frame_rows(rows, *frame);
    heading(rows, L"Requested and effective methods", L"Metadata belongs to this completed frame");
    auto const& plan = frame->plan;
    row(rows, L"Output",
        std::format(L"{} → {}", renderer::provider_label(plan.output_producer.requested),
                    renderer::provider_label(plan.output_producer.effective)));
    struct Selector {
        wchar_t const*   name;
        std::string_view key;
    };
    constexpr Selector choices[]{{L"Primary visibility", "primary_visibility"},
                                 {L"Shadows", "shadow_method"},
                                 {L"AO", "ao_method"},
                                 {L"Specular indirect", "specular_indirect"},
                                 {L"Diffuse indirect", "diffuse_indirect"},
                                 {L"Reconstruction", "reconstruction_method"}};
    for (auto const& [name, key] : choices) {
        auto const* choice = renderer::setting_provider(plan, key);
        if (!choice)
            continue;
        auto const method = renderer::effective_method_label(plan, key);
        if (choice->requested == renderer::FrameProvider::Unavailable) {
            if (plan.transport.surface || plan.transport.paths)
                row(rows, name, std::wstring(method));
            continue;
        }
        row(rows, name, std::format(L"{} → {}", renderer::provider_label(choice->requested), method));
    }
    if (plan.transport.surface || plan.transport.paths) {
        row(rows, L"Light transport",
            std::format(L"{} → {}{}", plan.requested.path_transport ? L"Path" : L"Composable",
                        !plan.available()         ? L"Unavailable"
                        : plan.integrates_paths() ? L"Path"
                                                  : L"Composable",
                        plan.requested.output == renderer::Output::PathReference ? L" (Reference override)" : L""));
    }
    for (auto reason : frame->plan.fallback_reasons()) {
        row(rows, L"Constraint", std::wstring(renderer::fallback_label(reason)));
    }
    auto geometry_readers = [&](renderer::FrameProduct product, std::wstring_view active_label, std::wstring_view cached_label) {
        std::wstring active, cached;
        for (std::size_t index = 0; index < frame->plan.passes.size(); ++index) {
            auto const& pass = frame->plan.passes[index];
            if (!pass.required || !renderer::includes(pass.reads, product))
                continue;
            if (!pass.execute && !renderer::includes(frame->plan.published, pass.writes))
                continue;
            auto& names = pass.execute ? active : cached;
            if (!names.empty())
                names += L" · ";
            names += stage_label(*frame, index);
        }
        if (!active.empty())
            row(rows, std::wstring(active_label), std::move(active));
        if (!cached.empty())
            row(rows, std::wstring(cached_label), std::move(cached));
    };
    geometry_readers(renderer::FrameProduct::RasterScene, L"Raster scene readers", L"Cached raster dependents");
    geometry_readers(renderer::FrameProduct::RayScene, L"Ray scene readers", L"Cached ray dependents");
    auto const& detail = frame->workload.detail_pages;
    auto const& routes = detail.routing;
    if (frame->plan.geometry_sources) {
        for (auto const& [source, count] : frame->plan.geometry_sources->sources) {
            row(rows, std::format(L"{} × {}", count, wide(source.producer)),
                std::format(L"{} · {} · rays {}", wide(source.topology), wide(source.surface), wide(source.ray_query)));
            if (!source.limitation.empty())
                row(rows, L"Source constraint", wide(source.limitation));
        }
    }
    auto const& publication = frame->context.publication;
    if (publication.request_id) {
        row(rows, L"Geometry source",
            std::format(L"World {} · revision {} · request {}", publication.world_id, publication.source_revision, publication.request_id));
        row(rows, L"View geometry", std::format(L"Scene {} · camera {:016x}", frame->scene_revision, frame->context.camera_revision));
    }
    if (routes.total()) {
        row(rows, L"TajsGeometry sections",
            std::format(L"{} paged · {} instanced · {} source · {} specialized", routes.paged, routes.dense, routes.exact(),
                        routes.specialized()));
        if (routes.small_meshes || routes.fragmented || routes.no_reduction)
            row(rows, L"Source geometry",
                std::format(L"{} small · {} fragmented · {} irreducible", routes.small_meshes, routes.fragmented, routes.no_reduction));
        if (routes.pending || routes.admission)
            row(rows, L"Source fallback", std::format(L"{} cooking · {} unfunded", routes.pending, routes.admission));
        if (routes.specialized()) {
            row(rows, L"Specialized geometry",
                std::format(L"{} terrain · {} deformed · {} other topology", routes.terrain, routes.dynamic, routes.topology));
            row(rows, L"Specialized surfaces", std::format(L"{} material · {} preselected", routes.material, routes.preselected));
        }
    }
    auto const& prep = detail.preparation;
    if (routes.total() || detail.pages || prep.select_ms || prep.publish_ms) {
        row(rows, L"Geometry CPU", std::format(L"{:.3f} ms selection · {:.3f} ms assembly", prep.select_ms, prep.assemble_ms));
        if (prep.publish_ms)
            row(rows, L"Geometry publication",
                std::format(L"{} · {:.3f} ms", prep.page_patch ? L"Page patch" : L"Full scene", prep.publish_ms));
        else
            row(rows, L"Geometry publication", L"Reused");
    }
    if (detail.feedback_overflow)
        row(rows, L"GPU page feedback", L"Capacity exceeded · CPU selection");
    else if (detail.watched_pages || detail.feedback_refresh)
        row(rows, L"GPU page feedback",
            std::format(L"{} candidates{}", detail.watched_pages, detail.feedback_refresh ? L" · refreshed" : L""));
    if (detail.pending_sources)
        row(rows, L"Geometry cooking", std::format(L"{} pending · using source meshes", detail.pending_sources));
    if (detail.pages) {
        row(rows, detail.fully_resident ? L"Mesh pages (all resident)" : L"Mesh pages",
            std::format(L"{} requested · {} admitted · {} resident", detail.requested, detail.admitted, detail.resident));
        row(rows, L"Page activity", std::format(L"{} uploaded · {} retained", detail.uploads, detail.retained));
        if (detail.degraded || detail.over_budget)
            row(rows, L"Page quality",
                std::format(L"{} degraded ({} partial) · {} unfunded", detail.degraded, detail.partial_pages, detail.over_budget));
        row(rows, L"Sparse buffer tiles", std::format(L"{} · {}", detail.reserved_tiles, bytes(detail.reserved_tiles * 65536ULL)));
        row(rows, L"Page payload", std::format(L"{} pinned · {} detail", bytes(detail.pinned_bytes), bytes(detail.resident_bytes)));
        if (detail.ancestor_bytes)
            row(rows, L"Included upper ranges", bytes(detail.ancestor_bytes));
        row(rows, L"Page allocations",
            std::format(L"{} active · {} alignment slack · {} spare", bytes(detail.committed_bytes), bytes(detail.allocation_slack_bytes),
                        bytes(detail.spare_bytes)));
        if (detail.backing_denied || detail.row_denied || detail.device_denied)
            row(rows, L"Page denials",
                std::format(L"{} backing ({} cap) · {} rows · {} device", detail.backing_denied, bytes(renderer::mesh_page_backing_limit),
                            detail.row_denied, detail.device_denied));
        row(rows, L"Page uploads",
            std::format(L"{} staged · {}", bytes(detail.staging_bytes), wide(renderer::mesh_page_fallback_name(detail.fallback))));
    }
    if (frame->plan.effective.visibility_buffer()) {
        auto const& upload = detail.visibility;
        row(rows, L"Visibility geometry",
            upload.resident_views ? std::format(L"Resident · {} views · {}", upload.resident_views,
                                                upload.header_bytes ? bytes(upload.header_bytes) + L" headers" : std::wstring(L"Reused"))
            : upload.header_bytes ? std::format(L"{} · {} meshes · {} payload · {} headers", upload.patched ? L"Patch" : L"Build",
                                                upload.meshes, bytes(upload.payload_bytes), bytes(upload.header_bytes))
                                  : L"Reused");
    }
    auto const& mips = frame->workload.material_mips;
    if (mips.streamed || mips.pinned || frame->plan.requested.material_mip_upload_kib) {
        if (mips.memory_pressure)
            row(rows, L"VRAM pressure",
                mips.pressure_reduced ? std::format(L"Texture detail reduced on {} textures", mips.pressure_reduced)
                                      : L"Finer mip uploads paused",
                true);
        else if (mips.pressure_reduced)
            row(rows, L"Viewport priority", std::format(L"Texture detail reduced on {} textures", mips.pressure_reduced), true);
        row(rows, L"Sparse texture residency",
            std::format(L"{} mapped tiles · {} suffix data reused", mips.mapped_tiles, bytes(mips.reused_bytes)));
        row(rows, L"Material mips",
            std::format(L"{} streamed · {} pinned · {} pending · {} deferred", mips.streamed, mips.pinned, mips.pending, mips.deferred));
        if (mips.gpu_admission_blocked)
            row(rows, L"Texture backing", L"GPU allocation denied for finer detail", true);
        row(rows, L"Texture demand",
            std::format(L"{} requested · {} resident · {} pending", bytes(mips.requested_bytes), bytes(mips.resident_bytes),
                        bytes(mips.pending_bytes)));
        if (mips.gpu_budget_bytes) {
            row(rows, L"GPU texture target",
                std::format(L"{} · {} over · {} blocked", bytes(mips.gpu_budget_bytes), bytes(mips.gpu_over_budget_bytes),
                            mips.gpu_budget_blocked),
                mips.gpu_over_budget_bytes || mips.gpu_budget_blocked);
            row(rows, L"CPU mip target", std::format(L"{} · {} over", bytes(mips.cpu_budget_bytes), bytes(mips.cpu_over_budget_bytes)),
                mips.cpu_over_budget_bytes != 0);
            row(rows, L"Texture evictions",
                std::format(L"{} GPU · {} CPU · {} CPU reloads", mips.gpu_evictions, mips.cpu_evictions, mips.cpu_reloads));
        }
        row(rows, L"Texture backing",
            std::format(L"{} pinned GPU payload · {} CPU mip chains", bytes(mips.pinned_bytes), bytes(mips.cpu_chain_bytes)));
        row(rows, L"Texture transfers",
            std::format(L"{} uploaded · {} copied since view opened", bytes(mips.uploaded_bytes), bytes(mips.copied_bytes)));
    }
    auto const& changes = frame->geometry_updates;
    row(rows, L"Geometry this frame",
        std::format(L"{} publications · {} ray repacks · {} atlas upload · {} GPU copied", changes.publications, changes.repacks,
                    bytes(changes.upload_bytes), bytes(changes.gpu_copy_bytes)));
    auto ray_atlas = [&](auto label, renderer::RayAtlasUpdateStats const& atlas) {
        if (atlas.action != renderer::RayAtlasAction::None) {
            row(rows, label,
                std::format(L"{} · {} · {} uploaded · {} copied", wide(renderer::ray_atlas_action_name(atlas.action)),
                            wide(renderer::ray_atlas_reason_name(atlas.reason)), bytes(atlas.upload_bytes), bytes(atlas.gpu_copy_bytes)));
        }
    };
    ray_atlas(L"Last primary ray atlas update", frame->workload.uploads.ray_atlas_update);
    ray_atlas(L"Last pose ray atlas update", frame->workload.uploads.ray_pose_atlas_update);
    auto const& particles = frame->workload.particles;
    if (particles.count) {
        row(rows, L"Particle placements",
            std::format(L"{} · {} · {} uploaded", particles.count, wide(renderer::particle_route_name(particles.route)),
                        bytes(particles.uploaded_bytes)));
        if (particles.route == renderer::ParticleRoute::Gpu)
            row(rows, L"Particle generation queue", particles.async_compute ? L"Compute" : L"Direct");
    }
    if (frame->temporal_history_frames)
        row(rows, L"Temporal history",
            std::format(L"{} frames since reset · {}", frame->temporal_history_frames,
                        frame->plan.temporal_history_used ? L"history enabled" : L"first frame"));
    auto const& gi = frame->plan.indirect;
    if (frame->plan.uses_probes) {
        auto const valid = gi.retained_cells + gi.probe_updates;
        row(rows, L"Active probe cache",
            std::format(L"{} / {} cells · {:.1f}% covered", valid, renderer::probe_cells_per_volume,
                        100.0 * valid / renderer::probe_cells_per_volume));
        row(rows, L"Probe work",
            std::format(L"{} / {} refreshed · {} retained · oldest {} frames", gi.probe_updates, gi.probe_requests, gi.retained_cells,
                        gi.oldest_retained_frames));
    }
    if (gi.reflection_pixels) {
        row(rows, L"Reflection rays",
            gi.reflection_queries && gi.reflection_requests
                ? std::format(L"{} / {} issued · {} slots", *gi.reflection_queries, *gi.reflection_requests, gi.reflection_slots)
                : std::format(L"{} slots · counts disabled", gi.reflection_slots));
    }
    auto const& work = frame->plan.shadow_work;
    if (renderer::maps_shadows(frame->plan.effective.technique) && (work.unmapped_rows || work.shared_rows))
        row(rows, L"Shadow atlas", std::format(L"{} samples without maps · {} sharing projections", work.unmapped_rows, work.shared_rows),
            true);
    if (frame->plan.pass(renderer::Stage::Shadow).required || frame->plan.pass(renderer::Stage::LocalShadows).required) {
        auto depth_status = [&](renderer::Stage stage, renderer::FrameProduct product) {
            if (!frame->plan.pass(stage).required)
                return L"inactive";
            if (frame->plan.executes(stage))
                return L"updating";
            return renderer::includes(frame->plan.published, product) ? L"cached" : L"unavailable";
        };
        row(rows, L"Shadow depth",
            std::format(L"Sun {} · local {}", depth_status(renderer::Stage::Shadow, renderer::FrameProduct::DirectionalShadow),
                        depth_status(renderer::Stage::LocalShadows, renderer::FrameProduct::LocalShadows)));
        row(rows, L"Shadow views",
            std::format(L"{} sun · {} of {} local · {} over budget", work.directional_views, work.selected_views, work.requested_views,
                        work.over_budget_views));
        if (work.deferred_views) {
            row(rows, L"Deferred shadow views", std::format(L"{} missing · oldest {} frames", work.missing_views, work.max_deferred_frames),
                work.missing_views != 0);
        }
    }
    row(rows, L"Frame generation inputs",
        !frame->plan.requested.frame_generation  ? L"Off"
        : frame->plan.effective.frame_generation ? L"Requested · ready"
                                                 : L"Requested · unavailable");
    auto const lighting = frame->plan.executes(renderer::Stage::Lighting);
    auto const path = frame->plan.executes(renderer::Stage::Reference);
    auto const preview = frame->plan.executes(renderer::Stage::Materials);
    if (lighting || path || preview) {
        heading(rows, L"Within shader passes", L"No separate GPU timestamps");
        auto const pass = path      ? (plan.effective.output == renderer::Output::PathReference ? L"Path reference" : L"Path transport")
                          : preview ? L"Material preview"
                                    : L"Surface lighting";
        auto const material = plan.executes(renderer::Stage::MaterialResolve) ? L"Split material resolve" : pass;
        row(rows, L"Material evaluation", material);
        row(rows, L"Texture sampling", material);
        if (path || (lighting && plan.effective.output != renderer::Output::ProbeDiffuse)) {
            row(rows, L"BRDF evaluation", pass);
            if (plan.analytic_lighting_enabled())
                row(rows, L"Light iteration", pass);
            if (plan.inline_local_shadows())
                row(rows, L"Inline local shadow rays", pass);
            if (path) {
                if (plan.analytic_lighting_enabled() && plan.effective.technique != renderer::Technique::Off)
                    row(rows, L"Shadow traversal", pass);
                if (plan.effective.environment_lighting)
                    row(rows, L"Sky on ray misses", pass);
            }
        }
    }
    heading(rows, L"Inactive stages");
    for (std::size_t index = 0; index < plan.passes.size(); ++index) {
        if (!plan.passes[index].required)
            row(rows, renderer::stages[index].label, L"Not required");
    }
}
void presentation(Readouts& rows, DiagnosticsView const& state) {
    viewport_interval(rows, state);
    heading(rows, L"Image and presentation lineage", L"Composition and Present records are CPU-side evidence");
    row(rows, L"Displayed / dropped frames", L"Not observed in-process · correlate an external PresentMon trace");
    auto const* snapshot = state.snapshot();
    unsigned    shown = 0;
    if (snapshot) {
        for (auto entry = snapshot->frames.rbegin(); entry != snapshot->frames.rend() && shown < 120; ++entry) {
            if (entry->kind == FrameKind::Editor || !matches_frame(*entry, state)) {
                continue;
            }
            row(rows, std::format(L"{} {}", frame_name(entry->kind), entry->id),
                std::format(L"host {} / view {} · image {} · render {}:{} · submission {} · {}{}", entry->host_id, entry->view_id,
                            entry->scene_image_id, entry->renderer_id, entry->source_frame_id, entry->submission_id,
                            entry->reused_image ? L"reused" : L"new", entry->generated ? L" · generated output" : L""));
            ++shown;
        }
    }
    if (shown == 0) {
        row(rows, L"Lineage", L"No frame summaries in this selection");
    }
}
void memory(Readouts& rows, DiagnosticsView const& state) {
    heading(rows, L"Process memory", L"Live sample · includes third-party allocations");
    row(rows, L"Sample age", age(state.process.end_qpc, state.process.qpc_frequency, state.settings.telemetry_stale_ms));
    row(rows, L"Private commit", state.process.memory_valid ? bytes(state.process.private_commit_bytes) : L"Not recorded");
    row(rows, L"Resident working set", state.process.memory_valid ? bytes(state.process.working_set_bytes) : L"Not recorded");
    row(rows, L"Peak working set", state.process.memory_valid ? bytes(state.process.peak_working_set_bytes) : L"Not recorded");
    row(rows, L"Process page faults",
        state.process.memory_valid ? std::to_wstring(state.process.page_faults) + L" cumulative" : L"Not recorded");
    row(rows, L"Process CPU",
        state.process.cpu_core_percent ? std::format(L"{:.1f}% · 100% = one logical core", *state.process.cpu_core_percent)
                                       : L"Not recorded");
    row(rows, L"Process I/O read / write",
        state.process.read_bytes && state.process.write_bytes
            ? bytes(*state.process.read_bytes) + L" / " + bytes(*state.process.write_bytes) + L" cumulative"
            : L"Not recorded");
    heading(rows, L"Native recorder storage", L"Requested CPU bytes; excludes other engine and library allocations");
    if (auto const& storage = state.recorder_storage) {
        row(rows, L"Recorder and staging", bytes(storage->implementation_bytes));
        row(rows, L"History live / peak", bytes(storage->history_live_bytes) + L" / " + bytes(storage->history_peak_bytes));
        row(rows, L"History allocation requests (cumulative)", std::to_wstring(storage->history_allocations));
    } else {
        row(rows, L"Recorder storage", L"Not recorded");
    }
    if (auto const& memory = state.gpu_memory) {
        auto const segment = [&](std::wstring const& label, std::optional<graphics::VideoMemorySample> const& sample) {
            row(rows, label,
                sample ? std::format(L"{} / {} · peak {} · available {}", bytes(sample->current.usage_bytes),
                                     bytes(sample->current.budget_bytes), bytes(sample->peak_usage_bytes), bytes(sample->headroom_bytes()))
                       : L"Unavailable");
        };
        heading(rows, L"DXGI process memory", L"Usage / budget by segment · peak of observed samples");
        segment(L"Local", memory->local);
        segment(L"Nonlocal", memory->nonlocal);

        auto const allocation = [](graphics::ResourceMemoryStats const& stats) {
            return std::format(L"{} live / {} created · {} allocated · {} peak", stats.live_allocations, stats.allocation_count,
                               bytes(stats.allocated_bytes), bytes(stats.peak_allocated_bytes));
        };
        heading(rows, L"Engine GPU allocations", L"Live ranges include deferred releases");
        auto const& residency = memory->residency;
        auto const  limit = residency.policy.backing_limit_bytes;
        row(rows, L"Heap backing",
            std::format(L"{} in {} blocks · {} peak", bytes(memory->backing_bytes), memory->block_count,
                        bytes(residency.peak_backing_bytes)));
        row(rows, L"Device backing limit",
            std::format(L"{} · {} denied", limit == UINT64_MAX ? L"Device budget" : bytes(limit), residency.denials),
            memory->backing_bytes > limit);
        row(rows, L"Total", allocation(memory->total));
        row(rows, L"Of which awaiting release", bytes(memory->total.pending_retirement_bytes));
        auto const& streaming = memory->streaming;
        row(rows, L"Shared mesh pages and mips",
            std::format(L"{} live · {} peak · {} retiring", bytes(streaming.allocated_bytes), bytes(streaming.peak_allocated_bytes),
                        bytes(streaming.pending_retirement_bytes)));
        row(rows, L"Streaming allocation limit",
            std::format(L"{} · {} denied", streaming.limit_bytes == UINT64_MAX ? L"Device budget" : bytes(streaming.limit_bytes),
                        streaming.denials));
        auto const& admission = memory->admission;
        if (admission.last != graphics::AdmissionResult::None) {
            row(rows, L"Last optional allocation",
                std::format(L"{} requested · {} charged · {}", bytes(admission.requested_bytes), bytes(admission.charged_bytes),
                            wide(graphics::admission_name(admission.last))));
            row(rows, L"Peak optional allocations",
                std::format(L"{} requested · {} charged", bytes(admission.peak_requested_bytes), bytes(admission.peak_growth_bytes)));
            row(rows, L"Optional allocation limits",
                std::format(L"{} reserved · {} reduced · {} denied", bytes(admission.reserved_growth_bytes), admission.reductions,
                            admission.denials));
        }
        if (memory->total.unmeasured_allocations != 0U) {
            row(rows, L"Unmeasured allocations", std::to_wstring(memory->total.unmeasured_allocations));
        }
        for (std::size_t index = 0; index < memory->subsystems.size(); ++index) {
            auto const& stats = memory->subsystems[index];
            auto const& budget = residency.policy.budgets[index];
            auto const  denied = residency.denied[index];
            if (stats.allocation_count || denied || budget != graphics::ResidencyBudget{}) {
                auto const label = wide(graphics::memory_subsystem_names[index]);
                row(rows, label, allocation(stats), stats.allocated_bytes > budget.hard_bytes);
                if (stats.pending_retirement_bytes)
                    row(rows, label + L" awaiting release", bytes(stats.pending_retirement_bytes));
                if (denied || budget != graphics::ResidencyBudget{})
                    row(rows, label + L" budget",
                        std::format(L"Target {} · limit {} · priority {} · {} denied",
                                    budget.soft_bytes ? bytes(budget.soft_bytes) : L"Off",
                                    budget.hard_bytes == UINT64_MAX ? L"None" : bytes(budget.hard_bytes), budget.priority, denied));
            }
        }
    } else {
        row(rows, L"GPU memory", L"Disabled");
    }
    row(rows, L"Copy queue",
        std::format(L"{} submissions · {} · {} direct fallbacks", state.upload.copy_submissions, bytes(state.upload.copy_bytes),
                    state.upload.copy_fallbacks));
    row(rows, L"Upload reusable capacity", bytes(state.upload.reusable_capacity_bytes));
    row(rows, L"Upload staging bytes", bytes(state.upload.staged_bytes) + L" cumulative");
    row(rows, L"Upload allocations / reuse",
        std::format(L"{} reusable · {} transient · {} reuses · {} deferred resources", state.upload.reusable_allocations,
                    state.upload.transient_allocations, state.upload.reuses, state.upload.deferred_resources));
    auto const* snapshot = state.snapshot();
    if (snapshot) {
        heading(rows, L"Recent resource events", L"Engine-visible lifetimes; sizes are not assumed resident bytes");
        unsigned count = 0;
        for (auto event = snapshot->events.rbegin(); event != snapshot->events.rend() && count < 60; ++event) {
            if (event->kind == EventKind::Resource) {
                row(rows, wide(event->label.data()), wide(event->detail.data()));
                ++count;
            }
        }
        if (!count) {
            row(rows, L"Resource history", L"No retained resource events");
        }
    }
}
void shader_coverage(Readouts& rows, DiagnosticsView const& state, renderer::CompletedRenderFrame const& selected) {
    // Include settings changes so comparisons can exercise different variants.
    // Preparation, retained products and other views do not prove a pass ran.
    std::map<std::string_view, unsigned> selections;
    for (auto const& [name, stats] : state.shader_stats.variants)
        selections.emplace(name, 0U);
    unsigned records = 0;
    for (auto const& entry : state.history()) {
        auto const& frame = *entry;
        if (frame.status != Status::Valid || frame.renderer_id != selected.renderer_id ||
            frame.context.host_id != selected.context.host_id || frame.context.view_id != selected.context.view_id ||
            frame.context.project_generation != selected.context.project_generation ||
            frame.completion_sequence > selected.completion_sequence)
            continue;
        ++records;
        for (unsigned i = 0; i < frame.stage_shaders.size(); ++i)
            if (frame.plan.passes[i].execute && !frame.stage_shaders[i].empty())
                ++selections[frame.stage_shaders[i]];
        if (frame.plan.executes(renderer::Stage::Reference))
            for (auto const& kernel : frame.path_kernels)
                ++selections[kernel];
    }
    heading(rows, L"Shader coverage", L"Retained submissions through selection · same view and project · all settings");
    row(rows, L"Completed submissions", std::to_wstring(records));
    for (auto const& [name, count] : selections)
        row(rows, wide(name), count ? std::format(L"Pass selections · {}", count) : L"Not observed in this history");
}

void messages(Readouts& rows, DiagnosticsView const& state, bool shaders) {
    heading(rows, shaders ? L"Shaders and pipeline creation" : L"Diagnostic events",
            shaders ? L"Measured creation scopes and selected integrator" : L"Native recorder messages and failures");
    if (shaders) {
        if (auto frame = state.selected_frame()) {
            row(rows, L"Selected integrator", wide(frame->integrator));
            row(rows, L"Selected shader variant", wide(frame->shader_variant()));
            if (frame->plan.executes(renderer::Stage::Occlusion) && frame->plan.effective.ray_ambient_occlusion) {
                auto const mask = frame->plan.effective.ray_ao_sample_mask;
                row(rows, L"Ray AO sampling", std::format(L"{} rays per eligible pixel · mask 0x{:03x}", std::popcount(mask), mask));
            }
            row(rows, L"Ray counting status",
                std::format(L"{} · requested {} · instrumented {}{}", wide(status_name(frame->ray_counters.status)),
                            yes(frame->ray_counters.requested), yes(frame->ray_counters.instrumented),
                            frame->ray_counters.overflow ? L" · overflow" : L""));
            if (frame->ray_counters.status == Status::Valid) {
                auto const owner = frame->plan.ray_counter_stage();
                if (owner != renderer::Stage::Count)
                    row(rows, L"Counted pass", std::wstring(stage_label(*frame, static_cast<unsigned>(owner))));
                auto const&  counts = frame->ray_counters.values;
                double const queries = static_cast<double>(counts[0]) + counts[1];
                if (!frame->ray_counters.overflow && queries > 0) {
                    row(rows, L"Visits per query", std::format(L"{:.2f} TLAS · {:.2f} BLAS", counts[5] / queries, counts[6] / queries));
                    row(rows, L"Tests per query",
                        std::format(L"{:.2f} bounds · {:.2f} triangles", counts[2] / queries, counts[3] / queries));
                    if (counts[1])
                        row(rows, L"Any-hit blocker rate", std::format(L"{:.2f}%", 100.0 * counts[22] / counts[1]));
                }
                for (unsigned i = 0; i < renderer::ray_counter_count; ++i) {
                    row(rows, wide(renderer::ray_counter_names[i]), std::to_wstring(frame->ray_counters.values[i]));
                }
            }
        }
        row(rows, L"Current ray-counter policy",
            state.settings.ray_counters ? L"Requested · inspect instrumented records and backend availability"
                                        : L"Not recorded · ordinary shader variant");
        row(rows, L"Hardware shader evidence", L"Use RGA for compiled code and RGP for runtime traces");
        if (auto frame = state.selected_frame())
            shader_coverage(rows, state, *frame);
    }
    unsigned count = 0;
    if (auto const* snapshot = state.snapshot()) {
        for (auto event = snapshot->events.rbegin(); event != snapshot->events.rend() && count < 150; ++event) {
            bool const pending_span = event->kind == EventKind::CpuSpan && event->status == Status::Pending;
            bool const relevant = shaders ? !pending_span && (event->category == Category::Shader || event->category == Category::Pipeline)
                                          : event->kind == EventKind::Diagnostic || event->status == Status::Error ||
                                                event->status == Status::Canceled || event->status == Status::Dropped;
            if (relevant) {
                row(rows, wide(event->label.data()),
                    std::format(L"{} · {:.3f} ms · {}", wide(status_name(event->status)), milliseconds(event->begin, event->end),
                                wide(event->detail.data())),
                    event->status == Status::Error);
                ++count;
            }
        }
    }
    if (!count) {
        row(rows, L"History", L"No matching events in the retained selection");
    }
}
void hardware_rows(Readouts& rows, DiagnosticsView const& state) {
    auto const& profile = state.profile;
    auto const& current = profile.latest;
    auto const& before = profile.baseline;
    heading(rows, L"Live viewport profiling",
            profile.rgp() ? L"Radeon GPU Profiler · instrumented session" : L"Single viewport submission");
    if (!profile.rgp()) {
        row(rows, L"GPUPerfAPI", state.gpa ? wide(state.gpa->status()) : L"Unavailable");
        if (!state.gpa || !state.gpa->available()) {
            row(rows, L"AMD cache capture", L"Launch with tools/profiling/viewport_capture.py");
        }
    }
    if (!profile.message.empty())
        row(rows, L"Capture", wide(profile.message));
    if (state.frozen)
        row(rows, L"Frozen", L"Resume live to collect hardware samples");
    if (!state.selected_frame() || !state.selected_frame()->scene_gpu_ms())
        row(rows, L"Input required", L"Select a rendered viewport with GPU timestamps", true);
    if (!profile.rgp()) {
        row(rows, L"Compute lanes", L"CSVALUUtilization includes partially filled waves");
        row(rows, L"Occupancy", L"Streaming counter unavailable in discrete captures");
    }
    if (!current.frame)
        return;
    auto describe = [&](ViewportSample const& sample) {
        auto const& f = *sample.frame;
        return std::format(L"{} · view {} · frame {}:{} · {}×{}", wide(sample.provider), f.context.view_id, f.renderer_id, f.frame_id,
                           f.render_width, f.render_height);
    };
    if (before.frame)
        row(rows, L"A · pinned", describe(before));
    row(rows, L"B · latest", describe(current));
    auto const& b = *current.frame;
    auto const* a = before.frame.get();
    bool const compatible = a && a->context.project_generation == b.context.project_generation && a->context.view_id == b.context.view_id &&
                            a->adapter_luid_low == b.adapter_luid_low && a->adapter_luid_high == b.adapter_luid_high &&
                            a->render_width == b.render_width && a->render_height == b.render_height &&
                            a->display_width == b.display_width && a->display_height == b.display_height &&
                            before.provider == current.provider;
    if (a && !compatible)
        row(rows, L"Different workloads", L"Provider, project, view, adapter or size changed · deltas hidden", true);
    if (compatible && (a->render_settings_identity != b.render_settings_identity || a->scene_revision != b.scene_revision ||
                       a->stage_shaders != b.stage_shaders))
        row(rows, L"Workload changed", L"Scene, settings or shader differ · inspect before comparing", true);
    auto compare = [](double value, std::optional<double> old, std::wstring const& unit) {
        if (unit == L"requests" || unit == L"misses")
            return old ? std::format(L"{:.0f} → {:.0f}   Δ {:+.0f}", *old, value, value - *old) : std::format(L"{:.0f}", value);
        return old ? std::format(L"{:.3f} → {:.3f} {}   Δ {:+.3f} {}", *old, value, unit, value - *old, unit == L"%" ? L"pp" : unit)
                   : std::format(L"{:.3f} {}", value, unit);
    };
    if (current.samples) {
        heading(rows, L"Device cache samples",
                std::format(L"Driver frame {} · {} samples · {:.3f} ms", current.driver_frame, current.samples, current.submission_ms));
        row(rows, L"Scope", L"Containing GPU submission · other work may overlap");
    } else if (!current.metrics.empty())
        heading(rows, L"Viewport counters", L"Single sample · includes viewport record work");
    for (auto const& [name, metric] : current.metrics) {
        auto                  prev = before.metrics.find(name);
        std::optional<double> old;
        if (compatible && prev != before.metrics.end() && prev->second.unit == metric.unit)
            old = prev->second.value;
        row(rows, wide(name), compare(metric.value, old, wide(metric.unit)));
    }
    heading(rows, L"Scene timings", L"Individual frames · camera and animation can differ");
    if (auto ms = b.scene_gpu_ms())
        row(rows, L"Scene GPU", compare(*ms, compatible ? a->scene_gpu_ms() : std::nullopt, L"ms"));
    for (std::size_t i = 0; i < renderer::stages.size(); ++i) {
        auto measured = [i](auto const& f) { return f.plan.passes[i].execute && f.timings.available[i] && f.scene_gpu_ms().has_value(); };
        if (!measured(b)) {
            if (compatible && measured(*a))
                row(rows, std::wstring(stage_label(*a, i)), L"No timing in B");
            continue;
        }
        std::optional<double> old;
        if (compatible && measured(*a))
            old = a->timings.milliseconds[i];
        row(rows, std::wstring(stage_label(b, i)), compare(b.timings.milliseconds[i], old, L"ms"));
    }
    auto shader = [&](auto const& f, std::wstring const& title) {
        heading(rows, title, wide(f.shader_variant()));
        for (unsigned index = 0; index < f.stage_shaders.size(); ++index) {
            auto const stage = static_cast<renderer::Stage>(index);
            if (auto variant = f.stage_shader(stage); !variant.empty()) {
                row(rows, std::wstring(stage_label(f, index)), wide(std::string(variant)));
                for (auto const& [label, value] : shader_stat_rows(state.shader_stats, f, stage))
                    row(rows, label, value);
            }
        }
    };
    if (a)
        shader(*a, L"A · shader");
    shader(b, L"B · shader");
}

void device(Readouts& rows, DiagnosticsView const& state) {
    heading(rows, L"Device and tools", L"Reported capabilities; availability does not imply qualification");
    for (auto const& [name, value] : state.device) {
        row(rows, wide(name), wide(value));
    }
    auto const& caps = state.caps;
    row(rows, L"Shader model / binding tier",
        std::format(L"{}.{} / {}", static_cast<unsigned>(caps.shader_model) >> 4U, static_cast<unsigned>(caps.shader_model) & 15U,
                    static_cast<unsigned>(caps.resource_binding)));
    row(rows, L"Heap indexing / descriptor copies", yes(caps.direct_heap_indexing) + L" / " + yes(caps.gpu_descriptor_copy));
    row(rows, L"Wave operations",
        std::format(L"{} · {}–{} lanes", yes(caps.wave_operations), caps.wave_lane_minimum, caps.wave_lane_maximum));
    row(rows, L"Native 16-bit / enhanced barriers", yes(caps.native_16bit_operations) + L" / " + yes(caps.enhanced_barriers));
    row(rows, L"DXR / mesh shader tier",
        std::format(L"{} / {}", static_cast<unsigned>(caps.raytracing), static_cast<unsigned>(caps.mesh_shaders)));
    row(rows, L"System load sample age", age(state.system.sampled_qpc, state.system.qpc_frequency, state.settings.telemetry_stale_ms));
    heading(rows, L"Requested startup diagnostics", L"Compare with effective device state above; changes require restart");
    row(rows, L"D3D12 debug layer / GPU validation", yes(state.settings.api_validation) + L" / " + yes(state.settings.gpu_validation));
    row(rows, L"DRED breadcrumbs / page faults / contexts",
        yes(state.settings.dred_breadcrumbs) + L" / " + yes(state.settings.dred_page_faults) + L" / " + yes(state.settings.dred_contexts));
    row(rows, L"Whole-system CPU / busiest adapter engine",
        std::format(L"{} / {}", state.system.cpu < 0 ? L"Unavailable" : std::format(L"{}%", state.system.cpu),
                    state.system.gpu < 0 ? L"Unavailable" : std::format(L"{}%", state.system.gpu)));
    heading(rows, L"AMD ADLX", wide(graphics::vendor_status_name(state.vendor.status)));
    row(rows, L"Provider", wide(state.vendor.reason));
    row(rows, L"Sample age", age(state.vendor.end_qpc, state.vendor.qpc_frequency, state.settings.telemetry_stale_ms));
    bool const uncertain_alignment = state.vendor.source_clock_discontinuity || state.vendor.source_epoch_ms <= 0;
    row(rows, L"Source time alignment",
        state.vendor.status != graphics::VendorStatus::Available ? L"Not recorded"
        : state.vendor.source_clock_discontinuity                ? L"Uncertain · source clock discontinuity; QPC read bracket remains valid"
        : state.vendor.source_epoch_ms <= 0
            ? L"Uncertain · source epoch unavailable; QPC read bracket remains valid"
            : std::format(L"Epoch {} ms · observation bracket only; no GPU clock calibration", state.vendor.source_epoch_ms),
        state.vendor.status == graphics::VendorStatus::Available && uncertain_alignment);
    row(rows, L"Requested / effective interval",
        std::format(L"{} / {} ms", state.vendor.requested_interval_ms, state.vendor.effective_interval_ms));
    for (auto const& metric : state.vendor.metrics) {
        if (!metric.name.empty()) {
            row(rows, wide(metric.name),
                metric.value && metric.status == graphics::VendorStatus::Available
                    ? std::format(L"{:.2f} {}", *metric.value, wide(metric.unit))
                    : wide(graphics::vendor_status_name(metric.status)));
        }
    }
    row(rows, L"Driver / software", wide(state.vendor.driver_version) + L" / " + wide(state.vendor.software_version));
}
} // namespace

void Workspace::State::build_diagnostics_workspace(Item& root, Box b) {
    using ui::Role;
    auto const state = diagnostics_view;
    if (!state) {
        return;
    }
    auto&      shell = region(root, "diagnostics.workspace", Role::Panel, b, L"Diagnostics");
    auto const status_text = state->worker_busy ? L"Export / comparison worker running" : wide(session_state_name(state->session.state));
    bool const short_panel = b.height < 390.F && b.width >= 912.F;
    if (!short_panel)
        label(shell, "diagnostics.workspace.status", {14.F, 6.F, b.width - 28.F, 25.F}, status_text, muted);
    auto const action = [this, state](DiagnosticsAction requested) {
        if (state->command) {
            state->command(requested);
        }
        request();
    };
    bool const recording = state->session.state == SessionState::Recording || state->session.state == SessionState::PostTrigger;
    float      x = short_panel ? 169.F : 14.F, control_y = short_panel ? 6.F : 39.F;
    auto const slot = [&](float width, float height) {
        width = std::min(width, b.width - 28.F);
        if (x + width > b.width - 14.F) {
            x = 14.F;
            control_y += 32.F;
        }
        Box const bounds{x, control_y, width, height};
        x += width + 5.F;
        return bounds;
    };
    auto control = [&](std::string id, std::wstring text, float width, DiagnosticsAction requested, bool enabled = true,
                       bool active = false) {
        button(
            shell, std::move(id), slot(width, 27.F), std::move(text), [action, requested] { action(requested); },
            enabled && (requested == DiagnosticsAction::Stop || state->captures_available), active);
    };
    control("diagnostics.record", L"Record", 70.F, DiagnosticsAction::Record, !recording);
    control("diagnostics.stop", L"Stop", 57.F, DiagnosticsAction::Stop, recording || state->armed_spike || state->next_frame);
    control("diagnostics.next_frame", L"Next frame", 92.F, DiagnosticsAction::NextFrame, !recording);
    control("diagnostics.arm_spike", state->armed_spike ? L"Disarm spike" : L"Arm spike", 99.F, DiagnosticsAction::ArmSpike, !recording,
            state->armed_spike);
    control("diagnostics.export", L"Export", 67.F, DiagnosticsAction::Export, !state->worker_busy);
    control("diagnostics.startup", L"Export startup", 112.F, DiagnosticsAction::ExportStartup, !state->worker_busy);
    button(
        shell, "diagnostics.freeze", slot(91.F, 27.F), state->frozen ? L"Resume live" : L"Freeze view",
        [this, state] {
            state->freeze(!state->frozen);
            request();
        },
        true, state->frozen);

    x = 14.F;
    control_y += 36.F;
    auto filter = [&](std::string id, bool host) {
        auto const selected = host ? state->host_filter : state->view_filter;
        auto const title = !host && state->follow_viewport ? std::format(L"Viewport {}", selected.value_or(0))
                           : selected                      ? std::format(L"{} {}", host ? L"Host" : L"View", *selected)
                           : host                          ? L"All hosts"
                                                           : L"All views";
        button(shell, id, slot(122.F, 25.F), title, [this, state, host, id] {
            std::set<std::uint64_t> ids;
            if (auto const* snapshot = state->snapshot()) {
                for (auto const& frame : snapshot->frames) {
                    ids.insert(host ? frame.host_id : frame.view_id);
                }
            }
            std::vector<MenuItem> items;
            auto                  choose = [this, state, host](std::optional<std::uint64_t> id) {
                if (!host || (id && state->follow_viewport)) {
                    if (host)
                        state->view_filter.reset();
                    state->follow_viewport = false;
                }
                (host ? state->host_filter : state->view_filter) = id;
                state->selected_render.reset();
                state->scroll_y = 0;
                request();
            };
            if (!host) {
                items.push_back({.id = id + ".viewport", .label = L"Follow scene viewport", .choose = [this, state] {
                                     state->follow_viewport = true;
                                     state->host_filter.reset();
                                     state->view_filter = state->viewport_id;
                                     state->selected_render.reset();
                                     state->scroll_y = 0;
                                     request();
                                 }});
                for (auto const& frame : state->history())
                    ids.insert(frame->context.view_id);
                ids.erase(0);
            }
            items.push_back({.id = id + ".all", .label = host ? L"All hosts" : L"All views", .choose = [choose] { choose({}); }});
            for (auto value : ids) {
                items.push_back({.id = id + "." + std::to_string(value),
                                 .label = std::format(L"{} {}", host ? L"Host" : L"View", value),
                                 .choose = [choose, value] { choose(value); }});
            }
            if (auto const* widget = tree.find(id)) {
                open_menu("menu." + id, widget->bounds, std::move(items));
            }
        });
    };
    filter("diagnostics.filter.host", true);
    filter("diagnostics.filter.view", false);
    auto const selected = state->selected_frame();
    button(shell, "diagnostics.frame", slot(b.width < 1200.F ? 211.F : 350.F, 25.F),
           selected ? std::format(L"Scene {}:{} · view {}", selected->renderer_id, selected->frame_id, selected->context.view_id)
                    : L"No completed scene",
           [this, state] {
               std::vector<MenuItem> items;
               items.push_back({.id = "diagnostics.frame.latest", .label = L"Latest completed scene", .choose = [this, state] {
                                    state->freeze(false);
                                    state->selected_render.reset();
                                    request();
                                }});
               unsigned count = 0;
               for (auto frame = state->history().rbegin(); frame != state->history().rend() && count < 80; ++frame) {
                   if (!state->matches_document_frame((*frame)->context)) {
                       continue;
                   }
                   auto saved = *frame;
                   items.push_back({.id = std::format("diagnostics.frame.{}.{}", saved->renderer_id, saved->frame_id),
                                    .label = std::format(L"{}:{} · host {} / view {} · {}", saved->renderer_id, saved->frame_id,
                                                         saved->context.host_id, saved->context.view_id, scene_time(*saved)),
                                    .choose = [this, state, saved] {
                                        state->freeze(true);
                                        state->selected_render = saved;
                                        request();
                                    }});
                   ++count;
               }
               if (auto const* widget = tree.find("diagnostics.frame")) {
                   open_menu("menu.diagnostics.frame", widget->bounds, std::move(items), true);
               }
           });

    static constexpr std::array names{L"Overview", L"Timeline",         L"CPU",         L"GPU",      L"Presentation",     L"Startup",
                                      L"Memory",   L"Shaders and rays", L"Diagnostics", L"Captures", L"Device and tools", L"Hardware"};
    auto const                  select_page = [this, state](std::size_t page) {
        state->page = static_cast<DiagnosticsPage>(page);
        state->scroll_y = 0;
        request();
    };
    if (state->page == DiagnosticsPage::Timeline) {
        auto const zoom = state->timeline_zoom;
        auto const page = state->timeline_window;
        auto const choose = [this, state](unsigned scale, unsigned index) {
            state->timeline_zoom = scale;
            state->timeline_window = index;
            state->scroll_y = 0;
            request();
        };
        button(shell, "diagnostics.timeline.out", slot(80.F, 25.F), L"Zoom −", [=] { choose(zoom / 2, page / 2); }, zoom > 1);
        button(shell, "diagnostics.timeline.in", slot(80.F, 25.F), L"Zoom +", [=] { choose(zoom * 2, page * 2); }, zoom < 32);
        button(shell, "diagnostics.timeline.left", slot(60.F, 25.F), L"Earlier", [=] { choose(zoom, page - 1); }, page > 0);
        button(shell, "diagnostics.timeline.right", slot(60.F, 25.F), L"Later", [=] { choose(zoom, page + 1); }, page + 1 < zoom);
        button(
            shell, "diagnostics.timeline.fit", slot(72.F, 25.F), std::format(L"Fit {}/{}", page + 1, zoom), [=] { choose(1, 0); },
            zoom > 1);
    }
    if (state->page == DiagnosticsPage::Hardware) {
        auto&      profile = state->profile;
        bool const enabled = selected && selected->scene_gpu_ms().has_value() && selected->context.view_id;
        bool const gpa = state->gpa && state->gpa->available();
        button(
            shell, "diagnostics.hardware.profile", slot(138.F, 26.F), profile.pending() ? L"Capturing…" : L"Profile viewport",
            [this, state, selected] {
                state->profile.request(selected, state->gpa);
                request();
            },
            enabled && !state->frozen && !profile.pending() && (profile.rgp() || gpa));
        if (!profile.rgp() && gpa) {
            button(
                shell, "diagnostics.hardware.counter", slot(176.F, 26.F), wide(profile.counter),
                [this, state] {
                    std::vector<MenuItem> items;
                    for (std::string name : {"GPUBusy", "TexUnitBusy", "CSVALUBusy", "CSSALUBusy", "CSVALUUtilization", "LocalVidMemBytes",
                                             "L2CacheHit", "MemUnitBusy", "PSExportStalls", "CSALUStalledByLDSPerWave", "PreTessVALUBusy",
                                             "PreTessSALUBusy", "PostTessVALUBusy", "PostTessSALUBusy"}) {
                        items.push_back({.id = "diagnostics.counter." + name, .label = wide(name), .choose = [this, state, name] {
                                             state->profile.counter = name;
                                             request();
                                         }});
                    }
                    if (auto const* anchor = tree.find("diagnostics.hardware.counter"))
                        open_menu("diagnostics.counters", anchor->bounds, std::move(items), true);
                },
                gpa && !profile.pending());
        }
        button(
            shell, "diagnostics.hardware.frame", slot(126.F, 26.F), L"Use frame as B",
            [this, state, selected] {
                state->profile.latest = {.frame = selected, .provider = "GPU timestamps", .metrics = {}};
                state->profile.message.clear();
                request();
            },
            enabled && !profile.pending());
        button(
            shell, "diagnostics.hardware.pin", slot(90.F, 26.F), L"Pin B as A",
            [this, state] {
                state->profile.baseline = state->profile.latest;
                request();
            },
            bool(profile.latest.frame));
        button(
            shell, "diagnostics.hardware.clear", slot(72.F, 26.F), L"Clear A",
            [this, state] {
                state->profile.baseline = {};
                request();
            },
            bool(profile.baseline.frame));
    }
    float const page_y = control_y + 38.F;
    bool const  compact = b.width < 630.F || b.height < page_y + 352.F;
    if (compact) {
        button(shell, "diagnostics.pages", {14.F, short_panel ? 6.F : page_y, 150.F, 26.F}, names[static_cast<std::size_t>(state->page)],
               [this, select_page] {
                   if (auto const* anchor = tree.find("diagnostics.pages")) {
                       std::vector<MenuItem> items;
                       for (std::size_t i = 0; i < names.size(); ++i) {
                           items.push_back(
                               {.id = key("diagnostics.page", i), .label = names[i], .choose = [select_page, i] { select_page(i); }});
                       }
                       open_menu("diagnostics.page_menu", anchor->bounds, std::move(items));
                   }
               });
    } else {
        for (std::size_t i = 0; i < names.size(); ++i) {
            button(
                shell, key("diagnostics.page", i), {.x = 14.F, .y = page_y + 29.F * static_cast<float>(i), .width = 150.F, .height = 26.F},
                names[i], [select_page, i] { select_page(i); }, true, static_cast<std::size_t>(state->page) == i);
        }
    }
    Readouts rows;
    switch (state->page) {
        case DiagnosticsPage::Overview:
            overview(rows, *state);
            break;
        case DiagnosticsPage::Timeline:
            timeline(rows, *state, false);
            break;
        case DiagnosticsPage::Cpu:
            cpu_rows(rows, *state);
            break;
        case DiagnosticsPage::Gpu:
            gpu_rows(rows, *state);
            break;
        case DiagnosticsPage::Presentation:
            presentation(rows, *state);
            break;
        case DiagnosticsPage::Startup:
            timeline(rows, *state, true);
            break;
        case DiagnosticsPage::Memory:
            memory(rows, *state);
            break;
        case DiagnosticsPage::Shaders:
            messages(rows, *state, true);
            break;
        case DiagnosticsPage::Messages:
            messages(rows, *state, false);
            break;
        case DiagnosticsPage::Hardware:
            hardware_rows(rows, *state);
            break;
        case DiagnosticsPage::Device:
            device(rows, *state);
            break;
        case DiagnosticsPage::Captures:
            heading(rows, L"Local captures", L"Select A and B, then Compare");
            row(rows, L"Current session",
                std::format(L"{} events · {} frames · {} dropped events · {} dropped frames{}", state->session.event_count,
                            state->session.frame_count, state->session.dropped_events, state->session.dropped_frames,
                            state->session.truncated ? L" · truncated" : L""));
            row(rows, L"Pre-trigger detail", L"Native coarse records only; absent Tracy stacks cannot be reconstructed");
            if (state->comparison) {
                heading(rows, L"Comparison",
                        state->comparison->comparable ? L"Comparable configuration" : L"Qualified: review differences");
                for (auto const& difference : state->comparison->differences) {
                    row(rows, L"Difference", wide(difference), true);
                }
                for (auto const& metric : state->comparison->metrics) {
                    row(rows, wide(metric.metric),
                        std::format(L"median {:.3f} → {:.3f} · Δ {:.3f} · n={} / {}", metric.before.median, metric.after.median,
                                    metric.median_delta, metric.before.count, metric.after.count));
                    row(rows, L"Distribution",
                        std::format(L"p95 {:.3f} → {:.3f} · p99 {:.3f} → {:.3f}{}", metric.before.p95, metric.after.p95, metric.before.p99,
                                    metric.after.p99,
                                    metric.before.tails_sufficient && metric.after.tails_sufficient ? L"" : L" · tails under-sampled"));
                }
            }
            break;
    }
    constexpr float line = 30.F;
    float const     content_x = compact ? 14.F : 179.F;
    float const     content_y = compact && !short_panel ? page_y + 32.F : page_y;
    Box const       bounds{.x = content_x,
                           .y = content_y,
                           .width = std::max(0.F, b.width - content_x - 28.F),
                           .height = std::max(0.F, b.height - content_y - 42.F)};
    float const     capture_toolbar_height = bounds.width < 324.F ? 73.F : 42.F;
    auto const      capture_rows =
        state->page == DiagnosticsPage::Captures ? static_cast<float>(state->captures.size()) * line + capture_toolbar_height : 0.F;
    auto const extent = static_cast<float>(rows.size()) * line + capture_rows;
    auto&      list = scroll(shell, "diagnostics.content", bounds, L"Diagnostics content", state->scroll_y, extent);
    float      y = -state->scroll_y;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        auto const& entry = rows[i];
        auto const  name_width = std::min(280.F, bounds.width * (compact ? .47F : .32F));
        auto const  inset = entry.indent > 0 ? 26.F + 14.F * static_cast<float>(entry.indent) : entry.group.empty() ? 4.F : 28.F;
        if (!entry.group.empty()) {
            bool const collapsed = state->collapsed_groups.contains(entry.group);
            auto& disclosure = button(list, "diagnostics.toggle." + entry.group, {.x = inset - 26.F, .y = y, .width = 24.F, .height = 26.F},
                                      (collapsed ? L"Expand " : L"Collapse ") + entry.name, [this, state, id = entry.group] {
                                          if (!state->collapsed_groups.erase(id))
                                              state->collapsed_groups.insert(id);
                                          request();
                                      });
            style_button(disclosure, collapsed ? Icon::ChevronRight : Icon::ChevronDown, false, true, true);
        }
        label(list, key("diagnostics.row.name", i), {.x = inset, .y = y, .width = std::max(0.F, name_width - inset - 6.F), .height = 27.F},
              entry.name, entry.heading ? accent : text, entry.heading || !entry.group.empty());
        label(list, key("diagnostics.row.value", i), {.x = name_width, .y = y, .width = bounds.width - name_width - 4.F, .height = 27.F},
              entry.value, entry.warning ? warning : muted);
        tooltips[key("diagnostics.row.name", i)] = entry.name;
        tooltips[key("diagnostics.row.value", i)] = entry.value;
        if (entry.bar_size > 0) {
            auto bar =
                node(key("diagnostics.row.bar", i), Role::None, {.x = 4.F, .y = y + 27.F, .width = bounds.width - 8.F, .height = 2.F});
            bar.on_paint = [begin = entry.bar_begin, size = entry.bar_size](Item const& self, ui::DrawList& draws) {
                auto region = self.bounds;
                region.x += region.width * static_cast<float>(std::clamp(begin, 0.0, 1.0));
                region.width *= static_cast<float>(std::clamp(size, 0.0, 1.0 - std::clamp(begin, 0.0, 1.0)));
                surface(draws, region, accent);
            };
            list.add(std::move(bar));
        }
        y += line;
    }
    if (state->page == DiagnosticsPage::Captures) {
        button(
            list, "diagnostics.captures.refresh", {.x = 4.F, .y = y, .width = 86.F, .height = 27.F}, L"Refresh",
            [action] { action(DiagnosticsAction::RefreshCaptures); }, state->captures_available && !state->worker_busy);
        button(
            list, "diagnostics.captures.compare", {.x = 96.F, .y = y, .width = 86.F, .height = 27.F}, L"Compare",
            [action] { action(DiagnosticsAction::Compare); }, !state->worker_busy && state->compare_before && state->compare_after);
        button(
            list, "diagnostics.captures.folder",
            {.x = bounds.width < 324.F ? 4.F : 188.F, .y = bounds.width < 324.F ? y + 31.F : y, .width = 130.F, .height = 27.F},
            L"Open capture folder", [action] { action(DiagnosticsAction::OpenCaptureFolder); },
            state->captures_available && state->settings.external_tools);
        y += capture_toolbar_height;
        // Keep semantic IDs tied to catalog indices while constructing only the
        // visible rows plus one row of overscan on either side.
        auto const count = static_cast<double>(state->captures.size());
        auto const first = static_cast<std::size_t>(std::clamp(std::floor(-static_cast<double>(y) / line) - 1.0, 0.0, count));
        auto const end = static_cast<std::size_t>(
            std::clamp(std::ceil((static_cast<double>(bounds.height) - y) / line) + 1.0, static_cast<double>(first), count));
        y += static_cast<float>(first) * line;
        for (auto i = first; i < end; ++i) {
            button(
                list, key("diagnostics.capture.before", i), {.x = 4.F, .y = y, .width = 32.F, .height = 25.F}, L"A",
                [this, state, i] {
                    state->compare_before = i;
                    request();
                },
                !state->captures[i].incomplete, state->compare_before == i);
            button(
                list, key("diagnostics.capture.after", i), {.x = 41.F, .y = y, .width = 32.F, .height = 25.F}, L"B",
                [this, state, i] {
                    state->compare_after = i;
                    request();
                },
                !state->captures[i].incomplete, state->compare_after == i);
            label(list, key("diagnostics.capture.name", i), {.x = 82.F, .y = y, .width = bounds.width - 86.F, .height = 26.F},
                  wide(state->captures[i].name));
            y += line;
        }
    }
    scrollbar(shell, "diagnostics.scroll", {.x = b.width - 22.F, .y = bounds.y, .width = 9.F, .height = bounds.height}, state->scroll_y,
              extent);
    label(shell, "diagnostics.message", {.x = 14.F, .y = b.height - 32.F, .width = b.width - 28.F, .height = 27.F},
          short_panel ? status_text + L" · " + wide(state->message) : wide(state->message), muted);
    tooltips["diagnostics.message"] = wide(state->message);
}
} // namespace tajs::editor
