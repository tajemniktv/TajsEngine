#pragma once

#include "engine/graphics/d3d12/device.h"
#include "engine/core/diagnostics/publication.h"
#include "engine/graphics/presentation/fsr_frame_generation.h"
#include "engine/graphics/descriptors/descriptor_heap.h"
#include "engine/graphics/diagnostics/gpu_timestamps.h"
#include "engine/platform/hdr_image.h"
#include "engine/renderer/frame/frame_pipelines.h"
#include "engine/renderer/frame/gpu_atmosphere.h"
#include "engine/renderer/diagnostics/completed_frame.h"
#include "engine/renderer/frame/frame_plan.h"
#include "engine/renderer/frame/frame_targets.h"
#include "engine/renderer/frame/viewport_overlay.h"
#include "engine/renderer/geometry/render_scene.h"
#include "engine/renderer/geometry/mesh_lod.h"
#include "engine/renderer/geometry/mesh_displacement.h"
#include "engine/renderer/geometry/terrain_lod.h"
#include "engine/renderer/indirect/diffuse_probes.h"
#include "engine/renderer/indirect/secondary_cache.h"
#include "engine/renderer/postprocess/eye_adaptation.h"
#include "engine/renderer/reconstruction/view_history.h"
#include "engine/renderer/reconstruction/fsr_upscaler.h"
#include "engine/renderer/shadows/shadow_system.h"
#include "engine/renderer/visibility/depth_pyramid.h"

#include <array>
#include <atomic>
#include <functional>
#include <span>

namespace tajs::renderer {
struct ClusterPreview;
struct SurfaceIdImage {
    unsigned                     width;
    unsigned                     height;
    std::vector<scene::EntityId> pixels;
};

struct LightingDrawCounts {
    GeometryDrawCounts geometry;
    unsigned           fullscreen_resolves = 0;
};

// Submission-owned renderers must be retained by every recording that uses them.
enum class RendererLifetime { WaitForIdle, SubmissionOwned };

[[nodiscard]] FramePublication world_requirements(scene::RenderWorldSnapshot const& world, FrameOptions const& frame);

// Own changed rows and share the static baseline across queued requests.
// A replacement render view can materialize a full publication if needed.
class InteractiveWorld {
public:
    InteractiveWorld(scene::RenderWorldSnapshot snapshot) : world_(std::move(snapshot)) {}
    [[nodiscard]] std::size_t queued_rows() const { return world_.sections.size(); }
    void set_camera(scene::Camera const& camera) { world_.camera = camera; }

private:
    friend class Renderer;
    friend class PosePublisher;
    scene::RenderWorldSnapshot                        world_;
    std::shared_ptr<scene::RenderWorldSnapshot const> base_;
    static void expand(scene::RenderWorldSnapshot& pose, scene::RenderWorldSnapshot const& base);
};

class PosePublisher {
public:
    InteractiveWorld capture(scene::RenderWorldSnapshot const& world);

private:
    std::shared_ptr<scene::RenderWorldSnapshot const> base_;
};

class Renderer {
public:
    Renderer(graphics::Device& graphics, std::filesystem::path const& assets, std::shared_ptr<RenderResources> resources = {},
             RendererLifetime       lifetime = RendererLifetime::WaitForIdle,
             scene::RayGeometryMode ray_geometry_mode = scene::RayGeometryMode::Rebuild, scene::RayBuildSettings ray_build = {});
    ~Renderer();
    void set_viewport_focused(bool focused);

    // Independent views can reuse immutable resources published on the same device.
    // Explicit publication is reserved for low-level fixtures and fixed previews.
    SceneUploadStats set_world(scene::RenderWorldSnapshot world, bool ray_queries);
    SceneUploadStats set_capture_world(scene::RenderWorldSnapshot world, std::span<FrameOptions const> frames, bool allow_rays = true);
    // Only interactive final lighting may use temporary fallback providers.
    SceneUploadStats set_interactive_world(scene::RenderWorldSnapshot world, FrameOptions const& frame);
    SceneUploadStats publish_interactive(InteractiveWorld input, FrameOptions const& frame);
    [[nodiscard]] scene::WorldChangeHistory const& world_changes() const { return scene_.changes(); }
    [[nodiscard]] scene::WorldRevision world_revision() const { return scene_.changes().current(); }
    [[nodiscard]] bool ray_build_pending() const { return scene_.ray_build_pending(); }
    [[nodiscard]] scene::RayBuildSettings ray_build() const { return scene_.ray_build(); }
    // Synchronous CPU diagnostic for a closed receiver-to-emitter segment in
    // meters. A terrain LOD publication also advances the scene revision.
    [[nodiscard]] GeometryPublication geometry_publication() const { return {diagnostics_id_, scene_revision_}; }
    [[nodiscard]] ShadowPublication shadow_publication() const { return geometry_publication(); }
    [[nodiscard]] SourceProjection project_source(GeometryPublication expected, scene::EvaluatedSurfaceKey surface, DirectX::XMFLOAT3 start,
                                                  DirectX::XMFLOAT3 end) const {
        return scene_.source_projection_view(geometry_publication()).project(expected, surface, start, end);
    }
    // Returns only a matching, completed GPU diagnostic from the live publication.
    [[nodiscard]] std::optional<ShadowReceiverResult> shadow_receiver(ShadowReceiverRequest request) const;
    [[nodiscard]] ShadowSegmentResult trace_shadow_segment(DirectX::XMFLOAT3 receiver_m, DirectX::XMFLOAT3 emitter_m,
                                                           std::optional<ShadowPublication> expected = {}) const {
        return scene_.shadow_segment_view(shadow_publication()).trace(receiver_m, emitter_m, expected);
    }
    // Resize scene products between lists. The application's swap chain has an independent size.
    void resize(unsigned width, unsigned height);
    // Resolve internal rendering size and reconstruction resources before opening a list.
    void prepare(scene::Camera const& camera, FrameOptions const& requested);
    // Interactive callers poll between command lists. Synchronous hosts resolve
    // the same frame's required recipes in record().
    PipelinePreparation poll_pipelines(scene::Camera const& camera, FrameOptions const& requested);
    void retry_pipelines() {
        pipelines_.retry();
        depth_pyramid_.retry_pipelines();
        eye_adaptation_.retry_pipelines();
        scene_.retry_culling_pipeline();
    }
    // Record one scene frame into the Device's active direct list. Submit that list once, in order.
    // Scene publication and resizes take place between lists.
    void record(scene::Camera const& camera, FrameOptions const& requested, scene::Bounds const* selection = nullptr,
                std::span<OverlayTriangle const> overlay = {});
    // The host submits intermediate lists without presenting, then starts
    // a fresh list. The last list remains open for HUD and presentation.
    void record_for_display(scene::Camera const& camera, FrameOptions const& requested, std::function<void()> const& next_submission,
                            scene::Bounds const* selection = nullptr, std::span<OverlayTriangle const> overlay = {});
    // Rebuild the display preview's post-tonemap overlays from the last recorded scene products.
    void record_preview_overlay(scene::Bounds const* selection, std::span<OverlayTriangle const> overlay = {});
    // Read-only display-encoded UNORM image. Sample in this list after record, or in a later list on
    // this Device's direct queue. The renderer owns the resource and transitions it when recording.
    // Re-query after a resize, which returns an empty view until the new target has been recorded.
    // Recorded references on the direct queue outlive resize via fence retirement.
    PreviewTexture preview_texture() const;
    PreviewTexture hudless_texture() const;
    // Transparent display-encoded RGBA with premultiplied RGB.
    PreviewTexture overlay_texture() const;
    std::optional<graphics::FrameGenerationInput> frame_generation_inputs() const;
    void draw(scene::Camera const& camera, FrameOptions requested, FrameExecution execution = FrameExecution::Wait,
              scene::Bounds const* selection = nullptr, std::span<OverlayTriangle const> overlay = {});
    void reset_surface_history();
    void camera_moved();
    std::vector<std::uint8_t> capture();
    SurfaceIdImage capture_surface_ids();
    // Optional aggregate diagnostic readback of the latest indirect camera draws.
    std::vector<unsigned> capture_culling_counts();
    [[nodiscard]] CullingDecisions capture_culling_decisions();
    [[nodiscard]] GeometryTrace capture_geometry_trace();
    [[nodiscard]] DepthPredictionCounts capture_depth_prediction();
    // Raw D32 camera depth and R32G32 instance/primitive words for exact comparison.
    struct VisibilityReadback {
        std::vector<std::uint8_t> depth, identities;
    };
    [[nodiscard]] VisibilityReadback capture_visibility();
    struct SourceHit {
        scene::EntityId entity = 0, foliage_owner = 0;
        unsigned        primitive = 0, triangle = ~0U;
        bool            front_face = false;
        bool operator==(SourceHit const&) const = default;
    };
    // Row-major raster hits. Background has entity zero, simplified faces have triangle ~0U.
    [[nodiscard]] std::vector<SourceHit> capture_source_hits();
    // Row-major 8x8 tiles. Each has a byte count and 15 analytic light slots.
    // 255 means evaluate the ordinary complete tree at each receiver.
    [[nodiscard]] std::vector<std::uint8_t> capture_receiver_lights();
    [[nodiscard]] SecondaryMeasurements capture_secondary();
    // In dirty view order: primary, invalidated cascades, then local atlas slices.
    std::vector<std::vector<unsigned>> capture_shadow_culling_counts();
    // Scene radiance or raw floating diagnostics (world normals/roughness, UV motion/depth/validity).
    platform::LinearImage capture_linear(Output output = Output::Lighting);
    [[nodiscard]] unsigned sky_lighting_age() const { return atmosphere_.lighting_age(); }
    unsigned path_samples() const { return interrupted_->load() ? 0U : history_.path_samples(); }
    unsigned path_phase() const { return interrupted_->load() ? 0U : history_.path_phase(); }
    scene::RayGeometryMode ray_geometry_mode() const { return scene_.ray_geometry_mode(); }
    bool temporal_pending() const { return fsr_.active() ? fsr_.pending() : history_.temporal_pending(); }
    UpscalingStatus const& upscaling_status() const { return fsr_.status(); }
    unsigned probes_pending() const { return last_plan_.uses_probes ? probes_.pending_count() : 0U; }
    [[nodiscard]] RenderScene::Footprints footprints() const { return scene_.footprints(); }
    [[nodiscard]] MaterialMipStats const& material_mips() const { return scene_.material_mips(); }
    PassTimings const& timings() const { return timings_; }
    FramePlan const& frame_plan() const { return last_plan_; }
    LightingDrawCounts const& lighting_draws() const { return lighting_draws_; }
    TerrainLodStatus const& terrain_lods() const { return terrain_lod_status_; }
    GeometryRowLayout const* geometry_rows() const { return mesh_selection_.layout.get(); }
    PageDemandStats const& page_demand() const { return page_demand_; }
    MeshLodStatus const& mesh_lods() const { return mesh_selection_.status; }
    // Missing detail from the last completed request pass for this publication.
    [[nodiscard]] std::span<MeshPageRequest const> mesh_page_requests() const {
        if (auto const& feedback = mesh_selection_.feedback; feedback && feedback->ready)
            return feedback->missing;
        return {};
    }
    [[nodiscard]] std::span<MeshPageUploadRange const> mesh_page_uploads() const { return mesh_selection_.uploads; }
    MeshDisplacementStatus const& mesh_displacement() const { return displacement_status_; }
    LocalShadowPageStats const& local_shadow_pages() const { return shadows_.local_page_stats(); }
    [[nodiscard]] std::span<LocalShadowRequest const> local_shadow_schedule() const { return shadows_.local_schedule(); }
    [[nodiscard]] unsigned shadows_pending() const { return last_plan_.shadow_work.deferred_views + last_plan_.directional_pages.pending; }
    [[nodiscard]] std::vector<RayMeshLayout> ray_mesh_layouts() const { return scene_.ray_mesh_layouts(); }
    [[nodiscard]] ParticleInstanceStatus particle_instances() const { return scene_.particle_instances(); }
    void set_diagnostic_context(RenderDiagnosticContext value) noexcept { diagnostic_context_ = value; }
    void collect_diagnostics();
    [[nodiscard]] std::shared_ptr<CompletedRenderFrame const> latest_completed_frame() const;
    [[nodiscard]] std::vector<std::shared_ptr<CompletedRenderFrame const>> diagnostics_history(std::uint64_t after_frame = 0) const;
    [[nodiscard]] std::uint64_t diagnostics_id() const { return diagnostics_id_; }
    [[nodiscard]] std::uint64_t last_recorded_frame_id() const { return last_recorded_frame_id_; }

private:
    std::vector<std::uint8_t> read_visibility_identities();
    [[nodiscard]] FrameAvailability availability(scene::Camera const& camera, FrameOptions const& requested) const;
    PipelinePreparation prepare_pipelines(FramePlan const& plan, bool wait);
    SceneUploadStats stage_world(scene::RenderWorldSnapshot world, FrameOptions const& request, FramePublication publication,
                                 bool interactive, scene::RenderWorldSnapshot const* base = nullptr);
    SceneUploadStats accept_publication(ScenePublication const& publication);
    SceneUploadStats publish_world(scene::RenderWorldSnapshot world, bool ray_queries, bool defer_rays, unsigned stream_cpu_mib,
                                   MeshLodSelection* stable_selection = nullptr);
    void bind_view(ID3D12GraphicsCommandList& list, D3D12_GPU_VIRTUAL_ADDRESS constants, bool ray_diagnostics = false) const;
    void draw_camera_depth(ID3D12GraphicsCommandList& list, FramePlan const& plan, bool recovery = false);
    void draw_surfaces(ID3D12GraphicsCommandList& list, FramePlan const& plan, DirectX::XMMATRIX const& centered_inverse_projection);
    void require_frame_products() const;
    void finish_surface_frame(DirectX::XMFLOAT4X4 const& view_projection);
    void draw_visibility(ID3D12GraphicsCommandList& list, FrameOptions const& options) const;
    void draw_occlusion(ID3D12GraphicsCommandList& list, DirectX::XMMATRIX const& projection, FrameOptions const& options,
                        bool counters) const;
    void draw_local_shadow_mask(ID3D12GraphicsCommandList& list, FramePlan const& plan);
    void draw_lighting(ID3D12GraphicsCommandList& list, FramePlan const& plan, D3D12_GPU_VIRTUAL_ADDRESS constants,
                       DiagnosticBuffer const* receiver);
    void record_frame(scene::Camera const& camera, FrameOptions const& requested, scene::Bounds const* selection,
                      std::span<OverlayTriangle const> overlay, bool allow_sky_reuse, FrameExecution execution, bool for_display = false);
    void draw_sky(ID3D12GraphicsCommandList& list, DirectX::XMMATRIX const& centered_inverse_projection) const;
    void draw_reflections(ID3D12GraphicsCommandList& list, DirectX::XMMATRIX const& view_projection, FramePlan const& plan, bool instrument,
                          bool secondary) const;
    void draw_material_preview(ID3D12GraphicsCommandList& list, FrameOptions const& options) const;
    void compose_radiance(ID3D12GraphicsCommandList& list, FramePlan const& plan) const;
    void draw_view_layers(ID3D12GraphicsCommandList& list, FrameOptions const& options, DirectX::XMMATRIX const& camera_view,
                          DirectX::XMMATRIX const& clip) const;

    struct PreviewInputs {
        DirectX::XMFLOAT4X4 view_projection;
        float               near_distance_m, far_distance_m;
        float               orthographic = 0.0F;
        unsigned            source;
    };

    enum class PreviewLayer { Complete, Scene, Overlay };
    void draw_preview(ID3D12GraphicsCommandList& list, FramePlan const& plan, PreviewInputs const& inputs, scene::Bounds const* selection,
                      std::span<OverlayTriangle const> overlay, PreviewLayer layer = PreviewLayer::Complete) const;

    graphics::Device& graphics_;
    std::uint64_t     diagnostics_id_ = diagnostics::next_id();
    std::uint64_t     last_recorded_frame_id_ = 0;
    std::uint64_t     recorded_scene_revision_ = 0;
    std::uint64_t     scene_revision_ = 0;
    std::uint64_t     proposal_scene_revision_ = 0;
    struct ReflectionHistoryKey {
        std::uint64_t scene;
        std::uint64_t camera;
        IndirectDebug diagnostic;
        bool operator==(ReflectionHistoryKey const&) const = default;
    };
    struct ProbeInputs {
        bool direct_diffuse, direct_specular, transmission;
        bool environment, specular, reduced_normals;
        bool operator==(ProbeInputs const&) const = default;
    };
    std::optional<ProbeInputs>               probe_inputs_;
    std::shared_ptr<std::atomic_bool>        interrupted_ = std::make_shared<std::atomic_bool>(false);
    std::optional<ReflectionHistoryKey>      reflection_history_;
    unsigned                                 reflection_cursor_ = 0;
    scene::WorldRevision                     probe_cursor_;
    diagnostics::PublicationKey              published_world_;
    RenderDiagnosticContext                  diagnostic_context_;
    RenderDiagnosticContext                  last_recorded_context_;
    SceneUploadStats                         scene_upload_stats_;
    FrameGeometryUpdates                     pending_geometry_updates_;
    std::shared_ptr<RendererDiagnosticState> diagnostic_state_;
    std::shared_ptr<RenderResources>         resources_;
    PassTimings                              timings_;
    FramePlan                                last_plan_;
    LightingDrawCounts                       lighting_draws_;
    PreviewInputs                            last_preview_inputs_{};
    scene::Camera                            last_camera_{};
    DirectX::XMFLOAT4X4                      last_inverse_view_projection_{};
    // Authoring/collision snapshots stay full resolution. Only the renderer's
    // transactional publication substitutes camera-selected meshes.
    std::shared_ptr<GeometryInventory const>  geometry_sources_;
    std::optional<scene::RenderWorldSnapshot> lod_source_;
    TerrainLodLayout                          terrain_layout_;
    std::vector<unsigned>                     terrain_levels_;
    TerrainLodStatus                          terrain_lod_status_{};
    MeshLodCache                              mesh_cache_{resources_.get()};
    PageDemandStats                           page_demand_{};
    std::uint64_t                             page_frame_ = 0;
    void accept_mesh_selection(MeshLodSelection&& selection);
    MeshLodSelection             mesh_selection_;
    std::optional<MeshLodWindow> mesh_window_;
    bool                         mesh_transfers_pending_ = false;
    MeshDisplacementCache        displacement_cache_;
    MeshDisplacementStatus       displacement_status_;
    bool                         lod_ray_queries_ = false;
    bool                         defer_rays_ = false;
    bool                         interactive_world_ = false;

    void prepare_cluster_preview(FramePlan const& plan);
    struct FrameSlot {
        std::shared_ptr<ClusterPreview>          cluster_preview;
        std::shared_ptr<graphics::GpuTimestamps> timestamps;
        std::shared_ptr<graphics::GpuTimestamps> detail_timestamps;
        std::shared_ptr<RayCounters>             ray_counters;
        Microsoft::WRL::ComPtr<ID3D12Resource>   constants, preview_constants, path_readback;

        explicit FrameSlot(graphics::Device& device);
    };

    std::vector<FrameSlot>    frame_slots_;
    RendererLifetime const    lifetime_;
    graphics::DescriptorHeap  rtvs_, dsvs_, srvs_, material_samplers_;
    RenderScene               scene_;
    ShadowSystem              shadows_;
    FramePipelines            pipelines_;
    FrameTargets              targets_;
    DepthPyramid              depth_pyramid_;
    GpuAtmosphere             atmosphere_;
    DiffuseProbes             probes_;
    SecondaryCache            secondary_;
    ViewHistory               history_;
    FsrUpscaler               fsr_;
    EyeAdaptation             eye_adaptation_;
    DirectX::XMFLOAT4X4       previous_surface_view_{};
    bool                      previous_surface_valid_ = false;
    bool                      camera_culling_ = false;
    D3D12_GPU_VIRTUAL_ADDRESS surface_instances_address_ = 0;
};
} // namespace tajs::renderer
