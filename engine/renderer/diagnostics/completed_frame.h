#pragma once

#include "engine/graphics/diagnostics/gpu_timestamps.h"
#include "engine/renderer/frame/frame_plan.h"
#include "engine/renderer/diagnostics/ray_counters.h"
#include "engine/scene/document.h"

#include <cstdint>
#include <string>
#include <memory>
#include <vector>

namespace tajs::renderer {
struct RenderDiagnosticContext {
    std::uint64_t view_id = 0;
    std::uint64_t host_id = 0;
    std::uint64_t update_id = 0;
    std::uint64_t project_generation = 0;
    std::uint64_t settings_revision = 0;
    std::uint64_t camera_revision = 0;
};

struct RenderWorkload {
    std::uint64_t instances = 0;
    std::uint64_t lights = 0;
    std::uint64_t meshes = 0;
    std::uint64_t mesh_uploads = 0;
    std::uint64_t texture_uploads = 0;
    std::uint64_t instance_upload_bytes = 0;
    // Recorded commands include indirect draws that may produce zero instances.
    std::uint64_t lighting_triangle_draws = 0;
    std::uint64_t lighting_line_draws = 0;
    std::uint64_t lighting_point_draws = 0;
    std::uint64_t lighting_indirect_draws = 0;
    std::uint64_t lighting_fullscreen_draws = 0;
    std::uint64_t pixel_samples = 0;
};

// Published only after its owning queue reaches a terminal state. Consumers own
// const snapshots; no fields borrow renderer slots, current settings or a scene.
struct CompletedRenderFrame {
    std::uint64_t                renderer_id = 0;
    std::uint64_t                frame_id = 0;
    std::uint64_t                completion_sequence = 0;
    std::uint64_t                scene_revision = 0;
    std::uint64_t                render_settings_identity = 0;
    std::uint32_t                adapter_luid_low = 0;
    std::uint32_t                adapter_luid_high = 0;
    RenderDiagnosticContext      context;
    std::uint64_t                recording_id = 0;
    std::uint64_t                submission_id = 0;
    std::uint64_t                fence_value = 0;
    std::uint64_t                record_begin_ns = 0;
    std::uint64_t                record_end_ns = 0;
    std::uint64_t                completed_ns = 0;
    diagnostics::Tick            record_begin_ticks = 0;
    diagnostics::Tick            record_end_ticks = 0;
    std::uint64_t                cpu_frequency = 0;
    std::uint32_t                cpu_clock_domain = 0;
    graphics::SubmissionSnapshot submission;
    diagnostics::Status          status = diagnostics::Status::Pending;
    FramePlan                    plan;
    PassTimings                  timings;
    scene::Camera                camera;
    unsigned                     render_width = 0, render_height = 0;
    unsigned                     display_width = 0, display_height = 0;
    unsigned                     path_sample_begin = 0, path_samples_generated = 0, path_samples_total = 0;
    std::string                  integrator;
    std::string                  shader_variant;
    graphics::GpuTimestampResult gpu;
    RayCounterResult             ray_counters;
    RenderWorkload               workload;
};
struct RendererDiagnosticState;
// Device callbacks publish here even after a view/renderer owner is destroyed.
// The bounded process history contains values only, never GPU/scene ownership.
[[nodiscard]] std::vector<std::shared_ptr<CompletedRenderFrame const>> completed_diagnostics_history(std::uint64_t after_completion = 0);
} // namespace tajs::renderer
