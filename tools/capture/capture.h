#pragma once

#include "engine/graphics/d3d12/device.h"
#include "engine/renderer/frame/frame_plan.h"
#include "engine/renderer/diagnostics/completed_frame.h"
#include "engine/renderer/transport/ray_scene.h"
#include "engine/renderer/geometry/mesh_lod.h"
#include "engine/renderer/geometry/render_scene.h"
#include "engine/renderer/geometry/mesh_displacement.h"
#include "engine/renderer/materials/material_mip_stats.h"
#include "engine/scene/document.h"

#include <filesystem>
#include <iosfwd>
#include <optional>
#include <array>
#include <string_view>
#include <vector>

namespace tajs::renderer {
class Renderer;
}

namespace tajs::capture {

struct CaptureOptions {
    std::filesystem::path                          input;
    std::filesystem::path                          capture_directory;
    std::filesystem::path                          report_path{};
    bool                                           validation = false;
    bool                                           ambient_occlusion = true;
    bool                                           screen_reflections = false;
    bool                                           gpu_frustum_culling = true;
    bool                                           timings = false;
    bool                                           linear_capture = false;
    bool                                           viewport_outputs = false;
    std::optional<scene::PrimaryVisibility>        primary_visibility{};
    std::optional<unsigned>                        debug_light;
    renderer::IndirectDebug                        indirect_debug = renderer::IndirectDebug::None;
    std::optional<renderer::ShadowReceiverRequest> shadow_receiver{};
    bool                                           all_scenes = false;
    bool                                           benchmark_sun = false;
    bool                                           geometry_trace = false;
    bool                                           interactive_publication = false;
    // Hosts can withhold the ray scene to exercise actual renderer fallbacks.
    bool                               publish_ray_scene = true;
    unsigned                           path_samples = 0;
    std::optional<unsigned>            path_bounces{};
    unsigned                           width = 1280;
    unsigned                           height = 720;
    std::optional<renderer::Output>    output;
    std::optional<renderer::Technique> technique;
    std::optional<scene::EntityId>     camera_entity;
    bool                               frame_bounds = false;
    std::filesystem::path              camera_route{};
};

struct RouteSample {
    std::uint64_t                                                                            pixel_samples = 0;
    renderer::Stage                                                                          ray_counter_stage = renderer::Stage::Count;
    renderer::RayCounterResult                                                               ray_counters{};
    renderer::FrameGeometryUpdates                                                           geometry_updates{};
    std::uint64_t                                                                            frame_id;
    std::uint64_t                                                                            submission_id;
    std::uint64_t                                                                            settings_identity;
    std::uint32_t                                                                            adapter_luid_low, adapter_luid_high;
    double                                                                                   draw_wait_ms;
    double                                                                                   cpu_record_ms;
    std::optional<double>                                                                    gpu_ms;
    unsigned                                                                                 terrain_chunks;
    std::uint64_t                                                                            terrain_triangles;
    renderer::MeshLodStatus                                                                  mesh_lod{};
    renderer::MeshDisplacementStatus                                                         displacement{};
    std::array<renderer::GeometrySubmissions, static_cast<unsigned>(renderer::Stage::Count)> submissions{};
    bool                                    detailed_gpu = false, details_truncated = false;
    std::vector<renderer::GpuDetail>        gpu_details;
    std::vector<renderer::GeometryInterval> geometry_intervals;
};

struct FrameReport {
    std::optional<renderer::GeometryTrace>        geometry_trace{};
    renderer::FramePlan                           plan;
    renderer::PassTimings                         timings;
    std::optional<unsigned>                       samples_per_pixel;
    std::optional<unsigned>                       path_sample_begin{};
    std::optional<float>                          requested_path_samples_per_frame{};
    std::filesystem::path                         display;
    std::filesystem::path                         linear{};
    std::filesystem::path                         entity_ids{};
    scene::Camera                                 camera;
    renderer::UpscalingStatus                     upscaling;
    scene::EntityId                               camera_entity = 0;
    std::optional<RouteSample>                    route_sample{};
    std::optional<renderer::ShadowReceiverResult> shadow_receiver{};
    std::optional<scene::EntityId>                composited_entity{};
    std::vector<renderer::LocalShadowRequest>     shadow_requests{};
    std::vector<renderer::RayMeshLayout>          ray_meshes{};
    renderer::MeshPageStatus                      pages{};
    std::vector<renderer::MeshPageUploadRange>    page_uploads{};
    renderer::MaterialMipStats                    material_mips{};
    renderer::RayAtlasUpdateStats                 ray_atlas_update{};
    renderer::RayAtlasUpdateStats                 ray_pose_atlas_update{};
    unsigned                                      completed_draws = 0;
};

struct SceneReport {
    renderer::RenderScene::Footprints footprints{};
    std::filesystem::path             path;
    std::size_t                       entities = 0;
    renderer::SceneUploadStats        uploads;
    graphics::GpuMemorySnapshot       gpu_memory;
    graphics::UploadStagingStats      staging;
    std::vector<FrameReport>          captures{};
    bool                              interactive_publication = false;
    double                            publication_ms = 0;
    std::size_t                       pending_at_publication = 0;
};

struct CaptureReport {
    unsigned                 width;
    unsigned                 height;
    std::vector<SceneReport> scenes{};
    bool                     camera_route = false;
    bool                     benchmark_sun = false;
};

[[nodiscard]] std::vector<renderer::FrameOptions> capture_frames(CaptureOptions const& options, scene::RenderSettings const& settings);
// The caller publishes the World once for the complete set and owns the
// renderer through convergence, readback and the last use of its resources.
FrameReport capture_frame(graphics::Device& device, renderer::Renderer& renderer, scene::Camera const& camera,
                          scene::EntityId camera_entity, renderer::FrameOptions frame, std::filesystem::path const& stem,
                          CaptureOptions const& options);
CaptureReport capture_batch(const CaptureOptions& options, const std::filesystem::path& assets, std::wostream* progress = nullptr);
void write_capture_report(std::ostream& out, const CaptureReport& report);

} // namespace tajs::capture
