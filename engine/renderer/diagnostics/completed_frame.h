#pragma once

#include "engine/core/diagnostics/publication.h"
#include "engine/graphics/diagnostics/gpu_timestamps.h"
#include "engine/renderer/frame/frame_plan.h"
#include "engine/renderer/diagnostics/ray_counters.h"
#include "engine/renderer/diagnostics/submissions.h"
#include "engine/renderer/geometry/mesh_pages.h"
#include "engine/renderer/geometry/particle_stats.h"
#include "engine/renderer/materials/material_mip_stats.h"
#include "engine/scene/document.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <memory>
#include <vector>

namespace tajs::renderer {
struct GeometryInterval {
    Stage         stage;
    std::string   label;
    std::uint64_t primitives = 0, vertex_invocations = 0, clip_input = 0, clip_output = 0, pixel_invocations = 0, passing_samples = 0;
};

// One row per bounce for a single submission. Matches the path queue header.
struct PathBounceCounters {
    std::uint32_t packets, active, misses, unlit, rejected, invalid_throughput, roulette, continued;
};
static_assert(sizeof(PathBounceCounters) == 32);
inline constexpr unsigned path_packet_size = 32;
inline constexpr unsigned path_counter_bytes = sizeof(PathBounceCounters) * scene::RenderSettings::max_path_bounces;

struct GpuDetail {
    Stage       stage = Stage::Count;
    std::string label;
    unsigned    parent = ~0U;
    double      milliseconds = 0;
    bool        valid = false;
};
struct RenderDiagnosticContext {
    std::uint64_t               view_id = 0;
    std::uint64_t               host_id = 0;
    std::uint64_t               update_id = 0;
    std::uint64_t               project_generation = 0;
    std::uint64_t               settings_revision = 0;
    std::uint64_t               camera_revision = 0;
    std::uint64_t               cadence_epoch = 0;
    diagnostics::PublicationKey publication;
};

struct RenderWorkload {
    std::uint64_t          instances = 0;
    std::uint64_t          lights = 0;
    std::uint64_t          surface_upload_bytes = 0;
    SceneUploadStats       uploads;
    MeshPageStatus         detail_pages{};
    MaterialMipStats       material_mips{};
    ParticleInstanceStatus particles{};
    // Recorded commands include indirect draws that may produce zero instances.
    std::uint64_t                                                        lighting_triangle_draws = 0;
    std::uint64_t                                                        lighting_line_draws = 0;
    std::uint64_t                                                        lighting_point_draws = 0;
    std::uint64_t                                                        lighting_indirect_draws = 0;
    std::uint64_t                                                        lighting_fullscreen_draws = 0;
    std::uint64_t                                                        pixel_samples = 0;
    bool                                                                 submission_counters = false;
    std::array<GeometrySubmissions, static_cast<unsigned>(Stage::Count)> submissions{};
};

// Shared with the path inspection shaders. Row indices are
// local to this publication. Raster supplies triangle identity separately.
struct PathSampleInspection {
    enum class State : unsigned { Unwritten, Miss, Hit };
    std::array<unsigned, 2> pixel{};
    State                   state{};
    unsigned                sample{};
    unsigned                row{}, source_triangle{}, front_face{}, raster{};
    std::array<float, 3>    position{};
    float                   roughness{};
    std::array<float, 3>    base_color{};
    float                   metallic{};
    std::array<float, 3>    normal{};
    float                   ior{};
    std::array<float, 2>    uv{};
    using RGB = std::array<float, 3>;
    std::array<RGB, static_cast<unsigned>(TransportTerm::Count)> contributions{};
    RGB                                                          radiance{}; // Independent actual integrator result before atmosphere.
    RGB const& term(TransportTerm t) const { return contributions.at(static_cast<unsigned>(t)); }
};
static_assert(offsetof(PathSampleInspection, contributions) == 88 && offsetof(PathSampleInspection, radiance) == 196);
static_assert(sizeof(PathSampleInspection) == 208);

// Published only after its owning queue reaches a terminal state. Consumers own
// const snapshots; no fields borrow renderer slots, current settings or a scene.
struct CompletedRenderFrame {
    std::uint64_t                renderer_id = 0;
    std::uint64_t                frame_id = 0;
    std::uint64_t                completion_sequence = 0;
    std::uint64_t                scene_revision = 0;
    FrameGeometryUpdates         geometry_updates;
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
    unsigned                     temporal_history_frames = 0;
    unsigned                     path_sample_begin = 0, path_samples_generated = 0, path_samples_total = 0;
    std::uint64_t                light_proposal_source_frame = 0;
    std::string                  integrator;

    std::array<std::string, static_cast<unsigned>(Stage::Count)> stage_shaders{};
    // Additional compute kernels submitted after generation. An indirect
    // dispatch can have zero groups. Selection alone says nothing about occupancy.
    std::vector<std::string>        path_kernels;
    std::vector<PathBounceCounters> path_bounces;
    [[nodiscard]] std::string_view stage_shader(Stage stage) const {
        if (stage == Stage::Count || !plan.executes(stage))
            return {};
        return stage_shaders[static_cast<unsigned>(stage)];
    }
    [[nodiscard]] std::string const& shader_variant() const {
        return stage_shaders[static_cast<unsigned>(plan.integrates_paths() ? Stage::Reference : Stage::Lighting)];
    }
    graphics::GpuTimestampResult        gpu;
    bool                                detailed_gpu = false, details_truncated = false;
    std::vector<GpuDetail>              gpu_details;
    std::vector<GeometryInterval>       geometry_intervals;
    RayCounterResult                    ray_counters;
    std::optional<ShadowReceiverSample> shadow_receiver{};
    std::optional<PathSampleInspection> path_inspection{};
    RenderWorkload                      workload;

    // Smoothed start-to-start interval of successful recordings from this
    // renderer. A host changes epoch across a pause in viewport rendering.
    // Effective settings can alternate as shadow and history products become
    // reusable. They identify profiler workloads, not breaks in the frame stream.
    double viewport_seconds = 0;
    void measure_cadence(CompletedRenderFrame const& previous) {
        viewport_seconds = 0;
        if (status != diagnostics::Status::Valid || previous.status != diagnostics::Status::Valid || renderer_id != previous.renderer_id ||
            frame_id <= previous.frame_id || context.view_id != previous.context.view_id || context.host_id != previous.context.host_id ||
            context.project_generation != previous.context.project_generation || context.cadence_epoch != previous.context.cadence_epoch ||
            plan.requested.output != previous.plan.requested.output || record_begin_ns <= previous.record_begin_ns ||
            cpu_clock_domain != previous.cpu_clock_domain)
            return;
        auto const interval = static_cast<double>(record_begin_ns - previous.record_begin_ns) * 1e-9;
        viewport_seconds = previous.viewport_seconds > 0 ? previous.viewport_seconds * 0.85 + interval * 0.15 : interval;
    }

    // Scene boundaries include timestamp gaps around inactive stages. They
    // exclude separate uploads, composition of the editor UI and Present.
    [[nodiscard]] std::optional<double> scene_gpu_ms() const {
        if (status != diagnostics::Status::Valid || gpu.status != diagnostics::Status::Valid || !gpu.frequency ||
            gpu.ticks.size() != stages.size() + 1U || !std::ranges::is_sorted(gpu.ticks)) {
            return std::nullopt;
        }
        return static_cast<double>(gpu.ticks.back() - gpu.ticks.front()) * 1000.0 / static_cast<double>(gpu.frequency);
    }
};
inline void record_publication_pending(CompletedRenderFrame const& frame) noexcept {
    diagnostics::record_publication(frame.context.publication, diagnostics::PublicationStage::Recorded, diagnostics::recorder(),
                                    frame.frame_id, frame.recording_id, frame.path_sample_begin, frame.path_samples_total);
}
inline void record_publication_retired(CompletedRenderFrame const& frame) noexcept {
    diagnostics::record_publication(frame.context.publication, diagnostics::PublicationStage::Retired, diagnostics::recorder(),
                                    frame.frame_id, frame.recording_id, frame.path_sample_begin, frame.path_samples_total, frame.status,
                                    frame.gpu.status);
}
struct RendererDiagnosticState;
// Device callbacks publish here even after a view/renderer owner is destroyed.
// The bounded process history contains values only, never GPU/scene ownership.
[[nodiscard]] std::vector<std::shared_ptr<CompletedRenderFrame const>> completed_diagnostics_history(std::uint64_t after_completion = 0);
} // namespace tajs::renderer
