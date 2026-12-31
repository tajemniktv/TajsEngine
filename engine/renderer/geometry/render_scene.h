#pragma once

#include "engine/graphics/commands/command_queue.h"
#include "engine/scene/world_changes.h"
#include "engine/graphics/memory/texture_upload.h"
#include "engine/renderer/emitters/lights.h"
#include "engine/renderer/frame/frame_options.h"
#include "engine/renderer/geometry/geometry_records.h"
#include "engine/renderer/geometry/primitive_pipeline.h"
#include "engine/renderer/geometry/particle_instances.h"
#include "engine/renderer/materials/material_textures.h"
#include "engine/renderer/transport/ray_scene.h"
#include "engine/renderer/transport/path_data.h"
#include "engine/renderer/shadows/shadow_receiver.h"
#include "engine/renderer/visibility/frustum_culling.h"

namespace tajs::renderer {
class ShadowSystem;
struct VisibilityUpload;
struct MeshChoice;
struct MeshLodSelection;

// Explicit readback diagnostics only. Hashes describe published bytes,
// including texture slots. Allocation IDs are local to this snapshot.
struct GeometryTraceRow {
    GeometryRow                logical{};
    scene::EvaluatedSurfaceKey key{};
    scene::PageResidency       residency{};
    unsigned                   lod = 0;
    bool                       casts_shadows = false;
    std::uint64_t              source_hash = 0, pose_hash = 0, previous_positions_hash = 0;
    std::uint64_t              geometry_hash = 0, material_hash = 0, transform_hash = 0;
    std::size_t                vertex_allocation = 0, index_allocation = 0;
    std::uint64_t              vertex_offset = 0, index_offset = 0;
    std::uint64_t              submitted_indices = 0, winning_pixels = 0;
};
struct GeometryTrace {
    scene::WorldRevision            world;
    std::uint64_t                   publication = 0, camera = 0;
    std::uint64_t                   surface_revision = 0, previous_surface_revision = 0;
    std::vector<std::uint64_t>      command_pixels;
    std::vector<GeometryTraceRow>   rows;
    std::optional<CullingDecisions> culling;
};

struct ScenePublication {
    SceneUploadStats stats;
    bool             radiance_changed = false;
    bool             temporal_changed = false;
};

enum class ViewLayerKind { Blend, Refraction, BlendedRefraction };

struct ViewLayerDraw {
    unsigned      row;
    float         depth;
    ViewLayerKind kind;
};

// CPU-recorded indexed draw and ExecuteIndirect calls. A block can produce
// zero or more GPU draws. Only explicit diagnostics read the visible counts.
struct GeometryDrawCounts {
    unsigned triangles = 0;
    unsigned lines = 0;
    unsigned points = 0;
    unsigned indirect = 0;
};

class RenderScene {
public:
    // Exact evaluated input face, or ~0U for a simplified replacement.
    static unsigned source_triangle(SceneInstance const& row, unsigned local);
    static bool has_back_receiver(std::span<SceneInstance const> sections);
    RenderScene(RenderResources& resources, std::filesystem::path const& assets, graphics::DescriptorHeap const& srvs,
                scene::RayGeometryMode ray_geometry_mode, scene::RayBuildSettings ray_build = {});
    [[nodiscard]] scene::RayBuildSettings ray_build() const { return ray_build_; }
    [[nodiscard]] scene::RayBuildSettings effective_ray_build() const {
        auto effective = ray_build_;
        effective.gpu_binary &= scene::supports_gpu_build(effective.traversal);
        return effective;
    }
    [[nodiscard]] bool gpu_binary_active() const { return rays_.gpu_binary_active(); }
    [[nodiscard]] std::vector<RayMeshLayout> ray_mesh_layouts() const { return rays_.mesh_layouts(instances_, records_.ray_rows()); }
    [[nodiscard]] bool ray_build_pending() const { return ray_build_pending_; }
    bool complete_ray_builds(bool wait, SceneUploadStats& stats);
    [[nodiscard]] scene::RayGeometryMode ray_geometry_mode() const { return ray_geometry_mode_; }
    [[nodiscard]] scene::RayGeometryMode effective_ray_geometry_mode() const {
        return ray_geometry_mode_ == scene::RayGeometryMode::SplitDeformations && !split_ray_geometry_ ? scene::RayGeometryMode::Refit
                                                                                                       : ray_geometry_mode_;
    }
    // Only substitutions within a stable camera-page layout. Structural edits use publish().
    std::optional<ScenePublication> replace_pages(std::span<MeshChoice const> previous, std::span<MeshChoice const> current,
                                                  ShadowSystem& shadows, float near_distance);
    ScenePublication publish(scene::RenderWorldSnapshot world, bool ray_queries, ShadowSystem& shadows, bool defer_rays = false,
                             unsigned stream_cpu_mib = 0, MeshLodSelection* stable_selection = nullptr);
    struct MeshFootprint {
        std::string name;
        std::size_t vertices, triangles, stride, vertex_bytes, index_bytes, coverage_bytes;
    };
    struct Footprints {
        std::vector<MeshFootprint>                      meshes;
        std::vector<MaterialTextures::TextureFootprint> textures;
    };
    [[nodiscard]] Footprints footprints() const;
    [[nodiscard]] MaterialMipStats const& material_mips() const { return material_textures_.mip_stats(); }
    [[nodiscard]] bool has_streamed_materials() const { return !material_textures_.current().streams.empty(); }
    bool update_material_mips(scene::Camera const& camera, unsigned width, unsigned height, unsigned budget_kib, unsigned gpu_mib = 2048,
                              unsigned cpu_mib = 512, bool yield_detail = false) {
        return material_textures_.update_mips(instances_, meshes_, camera, width, height, budget_kib, gpu_mib, cpu_mib, yield_detail);
    }
    void withdraw_material_mip_demand() { material_textures_.withdraw_mip_demand(); }
    [[nodiscard]] scene::WorldChangeHistory const& changes() const { return changes_; }
    [[nodiscard]] std::uint64_t visibility_bytes(bool layers) const;
    [[nodiscard]] bool visibility_fits_budget(bool layers) const;
    void prepare_visibility(ID3D12GraphicsCommandList& list, VisibilityUpload& upload, bool layers);
    [[nodiscard]] bool has_density_fields() const { return transport_.density != 0; }
    [[nodiscard]] bool has_absorption_spectra() const { return transport_.spectra != 0; }
    [[nodiscard]] unsigned prepare_path_data(ID3D12GraphicsCommandList& list, bool sample_emitters, PathMediaTables media);
    PipelinePreparation poll_culling_pipeline(FramePlan const& plan, bool wait, bool feedback) {
        return culling_.poll_pipeline(resources_, plan, wait, feedback);
    }
    void retry_culling_pipeline() { culling_.retry_pipeline(); }
    void cull(ID3D12GraphicsCommandList& list, DirectX::XMFLOAT4X4 const& view_projection, FrameOptions const& options,
              DepthPyramid const* depth = nullptr, ID3D12CommandSignature* identity = nullptr,
              DirectX::XMFLOAT4X4 const* depth_projection = nullptr);
    // Prepare after the command slot's fence has completed.
    D3D12_GPU_VIRTUAL_ADDRESS surface_instances(unsigned frame_slot, std::uint64_t& written_bytes);
    void finish_surface_frame();
    void reset_surface_history();
    void predicate_recovery(ID3D12GraphicsCommandList& list) const { culling_.predicate_recovery(list); }
    void draw_ordered_depth(ID3D12GraphicsCommandList& list, bool recovery) const;
    void draw(ID3D12GraphicsCommandList& list, bool use_culling, bool include_view_layers = false) const;
    void draw(ID3D12GraphicsCommandList& list, bool use_culling, PrimitivePipelines const& pipelines, bool include_view_layers = false,
              bool nontriangles_only = false, GeometryDrawCounts* recorded_draws = nullptr) const;
    // Draw rows retain source correspondence and are valid until the next publication.
    [[nodiscard]] std::vector<ViewLayerDraw> view_layers(DirectX::XMMATRIX const& camera_view, DirectX::XMMATRIX const* clip) const;
    void draw_view_layer(ID3D12GraphicsCommandList& list, unsigned row, PrimitivePipelines const& pipelines,
                         DirectX::XMMATRIX const* clip = nullptr) const;
    void draw_shadows(ID3D12GraphicsCommandList& list, unsigned view) const;
    void admit_detail_commands(unsigned limit);
    [[nodiscard]] unsigned prepare_shadow_culling(unsigned requested) { return culling_.prepare_shadows(requested); }
    void cull_shadows(ID3D12GraphicsCommandList& list, std::span<CullingVolume const> views, FrameOptions const& options) {
        culling_.record_shadows(list, views, options);
    }
    GeometrySubmissions take_submissions() {
        auto result = submissions_;
        submissions_ = {};
        return result;
    }
    void record_feedback(ID3D12GraphicsCommandList& list, std::shared_ptr<PageFeedback> const& feedback,
                         DirectX::XMFLOAT4X4 const& projection, DirectX::XMFLOAT4 const& forward, float near_plane,
                         bool perspective) const {
        culling_.record_feedback(list, feedback, projection, forward, near_plane, perspective);
    }
    SubmissionReadback copy_submission_counts(ID3D12GraphicsCommandList& list, bool shadows) const {
        return culling_.copy_counts(list, shadows);
    }
    [[nodiscard]] unsigned shadow_culling_capacity() const { return culling_.shadow_capacity(); }
    [[nodiscard]] std::vector<std::vector<unsigned>> capture_shadow_counts() { return culling_.capture_shadow_counts(); }
    [[nodiscard]] std::vector<unsigned> capture_culling_counts() { return culling_.capture_counts(); }
    [[nodiscard]] CullingDecisions capture_culling_decisions() { return culling_.capture_decisions(); }
    [[nodiscard]] DepthPredictionCounts capture_depth_prediction() { return culling_.capture_prediction(); }
    [[nodiscard]] bool has_instances() const { return instance_buffer_ != nullptr; }
    [[nodiscard]] ParticleInstanceStatus particle_instances() const;
    [[nodiscard]] ParticleInstanceStatus const& particle_publication() const { return particle_status_; }
    [[nodiscard]] bool has_gpu_particles() const { return bool(particles_); }
    [[nodiscard]] std::size_t instance_count() const { return instances_.size(); }
    // Used only when enabling mesh LODs on an already published world.
    [[nodiscard]] scene::RenderWorldSnapshot snapshot_for_lods(scene::Camera const& camera) const;
    [[nodiscard]] bool has_local_shadow_lights() const { return local_shadow_lights_; }
    [[nodiscard]] std::size_t light_count() const { return lights_.size(); }
    [[nodiscard]] std::optional<scene::EntityId> source_light(unsigned slot) const;
    [[nodiscard]] ShadowReceiverResult explain_receiver(ShadowPublication publication, std::uint64_t frame_id,
                                                        ShadowReceiverSample const& sample) const;
    [[nodiscard]] bool has_nontriangles() const { return nontriangles_.any(); }
    [[nodiscard]] NonTriangleTopologies nontriangle_topologies() const { return nontriangles_; }
    [[nodiscard]] bool has_ray_geometry() const { return rays_.has_geometry(); }
    [[nodiscard]] bool has_receiver_sources() const { return records_.has_receiver_sources(); }
    [[nodiscard]] bool has_back_transmission() const { return transport_.back != 0; }
    [[nodiscard]] bool has_medium_interfaces() const { return transport_.interfaces != 0; }
    [[nodiscard]] bool has_explicit_optical_interfaces() const { return transport_.explicit_optical_interfaces != 0; }
    [[nodiscard]] bool needs_extended_material() const { return transport_.extended_material != 0; }
    [[nodiscard]] bool has_unsupported_reflection_lobes() const { return transport_.unsupported_reflection_lobes != 0; }
    [[nodiscard]] bool has_complex_path_transport() const { return transport_.complex != 0; }
    [[nodiscard]] bool has_thin_path_transport() const { return !transport_.complex && transport_.thin != 0; }
    [[nodiscard]] bool ray_ready() const { return rays_.ready(); }
    // Borrowed until the next publication attempt.
    [[nodiscard]] SourceProjectionView source_projection_view(GeometryPublication publication) const {
        return {publication, rays_.prepared_acceleration(), instances_, records_.ray_rows()};
    }
    [[nodiscard]] ShadowSegmentView shadow_segment_view(ShadowPublication publication) const {
        return {publication, rays_.prepared_acceleration(), instances_, records_.ray_rows(), excluded_cells_, cell_source_.get()};
    }
    [[nodiscard]] bool has_view_layers() const { return !view_layers_.empty(); }
    [[nodiscard]] bool has_refractive_layers() const { return transport_.refractive_layers != 0; }
    [[nodiscard]] bool has_blended_refractive_layers() const { return transport_.blended_refractive_layers != 0; }
    [[nodiscard]] scene::Bounds const& bounds() const { return world_bounds_; }
    // Borrowed until the next publication. Fine pages require complete caster coverage.
    [[nodiscard]] std::span<SceneInstance const> source_instances() const { return instances_; }
    void trace_geometry(GeometryTrace& trace, std::span<SceneInstance const> original) const;
    [[nodiscard]] bool complete_shadow_depth() const { return excluded_cells_.empty(); }
    [[nodiscard]] bool has_environment() const { return environment_texture_ != nullptr; }
    [[nodiscard]] unsigned environment_peak_count() const;
    [[nodiscard]] scene::EvaluatedEnvironment const& environment() const { return environment_; }

private:
    RenderResources&                               resources_;
    graphics::Device&                              graphics_;
    graphics::DescriptorHeap const&                srvs_;
    MaterialTextures                               material_textures_;
    FrustumCulling                                 culling_;
    std::shared_ptr<RenderEnvironment const>       environment_texture_;
    scene::EvaluatedEnvironment                    environment_;
    scene::Bounds                                  world_bounds_{};
    bool                                           local_shadow_lights_ = false;
    std::vector<AnalyticLight>                     lights_;
    std::vector<scene::EvaluatedLight>             source_lights_;
    RayScene                                       rays_;
    scene::RayGeometryMode                         ray_geometry_mode_;
    scene::RayBuildSettings                        ray_build_;
    bool                                           ray_build_pending_ = false;
    bool                                           split_ray_geometry_ = false;
    std::shared_ptr<scene::RenderCellSource const> cell_source_;
    std::vector<scene::EntityId>                   excluded_cells_;
    Microsoft::WRL::ComPtr<ID3D12Resource>         light_buffer_, light_tree_buffer_, local_shadow_matrices_;

    mutable GeometrySubmissions submissions_;
    bool                        direct_singletons_ = false;
    struct DrawVisibility {
        bool     indirect = false;
        bool     shadow = false;
        unsigned view = 0;
    };
    void draw_batches(ID3D12GraphicsCommandList& list, std::span<CullingBatch const> batches, DrawVisibility visibility,
                      bool opaque_only = false, PrimitivePipelines const* pipelines = nullptr, bool nontriangles_only = false,
                      GeometryDrawCounts* recorded_draws = nullptr) const;
    std::shared_ptr<RenderVisibilityGeometry const> visibility_geometry_;
    std::shared_ptr<RenderVisibilityGeometry const> previous_visibility_;
    Microsoft::WRL::ComPtr<ID3D12Resource>          path_data_;
    std::optional<unsigned>                         mesh_light_count_;
    PathMediaTables                                 path_media_{};
    RenderMeshMap                                   meshes_;
    // Immutable placement ranges survive one-to-one page substitutions.
    struct PlacementRange {
        unsigned first, count;
    };
    std::unordered_map<assets::MeshAsset const*, std::vector<PlacementRange>> page_placements_;
    struct LayerRanges;
    LayerRanges const* ordered_ranges(std::shared_ptr<assets::MeshAsset const> const& source) const;
    mutable std::unordered_map<assets::MeshAsset const*, std::shared_ptr<LayerRanges>> layer_ranges_;
    mutable std::array<std::optional<std::uint64_t>, 2>                                visibility_bytes_{};
    mutable std::array<bool, 2>                                                        direct_streams_{};
    mutable std::array<std::uint64_t, 2>                                               resident_table_bytes_{};
    [[nodiscard]] std::shared_ptr<RenderVisibilityGeometry const>
    bind_geometry_streams(std::span<std::shared_ptr<assets::MeshAsset const> const> sources, VisibilityUpload& upload);
    bool     visibility_layers_ = false;
    unsigned resident_views_ = 0;
    [[nodiscard]] std::vector<std::shared_ptr<assets::MeshAsset const>> visibility_sources(bool layers) const;
    void invalidate_visibility(bool retain);
    void publish_changes(scene::WorldChanges& changes, ShadowSystem& shadows, float near_distance, bool reset_atlas,
                         std::span<scene::Bounds const> overflow_casters);
    FrustumCulling::Publication prepare_batches(std::span<SceneInstance const> sections, std::span<GeometryRow const> membership,
                                                RenderMeshMap const& meshes, ID3D12Resource* generated, std::vector<CullingBatch>& batches,
                                                std::vector<CullingBatch>& shadows, bool animated, SceneUploadStats& stats);
    void upload_meshes(std::span<SceneInstance const* const> sources, RenderMeshMap& meshes);
    bool prepare_ray_meshes(std::span<SceneInstance const> sections, std::span<unsigned const> ray_rows, RenderMeshMap const& meshes,
                            bool defer_rays, SceneUploadStats& stats);
    std::vector<RayInstanceInput> ray_placements(std::span<SceneInstance const> sections, std::span<unsigned const> ray_rows,
                                                 RenderMeshMap const& meshes, SceneUploadStats& stats);
    Microsoft::WRL::ComPtr<ID3D12Resource>                                                 instance_buffer_;
    NonTriangleTopologies                                                                  nontriangles_;
    scene::WorldChangeHistory                                                              changes_;
    std::shared_ptr<scene::AnimationLayout const>                                          animation_layout_;
    GeometryRecords                                                                        records_;
    std::vector<SceneInstance>                                                             instances_;
    std::vector<InstanceData>                                                              instance_data_;
    std::filesystem::path                                                                  particle_shaders_;
    ParticleInstanceStatus                                                                 particle_status_;
    std::shared_ptr<ParticleInstances const>                                               particles_, previous_particles_;
    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, graphics::CommandQueue::slot_count> particle_surfaces_;
    Microsoft::WRL::ComPtr<ID3D12Resource>                                                 advanced_material_buffer_;
    std::vector<GpuAdvancedMaterial>                                                       advanced_materials_;
    std::vector<CullingBatch>                                                              batches_;
    std::vector<CullingBatch>                                                              shadow_batches_;
    std::vector<unsigned>                                                                  view_layers_;

    struct PreviousSurface {
        std::shared_ptr<assets::MeshAsset const> mesh;
        DirectX::XMFLOAT4X4                      transform;
    };

    using SurfaceKey = scene::EvaluatedSurfaceKey;

    struct SurfaceKeyHash {
        std::size_t operator()(SurfaceKey const key) const noexcept {
            return std::hash<scene::EntityId>{}(key.entity ^ (std::uint64_t{key.primitive} << 32) ^ key.page ^ key.foliage_owner);
        }
    };

    struct TransportCounts {
        std::int64_t back = 0, interfaces = 0, complex = 0, thin = 0, density = 0, spectra = 0;
        std::int64_t refractive_layers = 0, blended_refractive_layers = 0, explicit_optical_interfaces = 0, extended_material = 0,
                     unsupported_reflection_lobes = 0;
        void apply(SceneInstance const& row, int delta);
    } transport_;

    struct SurfaceSlot {
        // Revisions describe coverage except for these rows, accumulated
        // while the command slot is in flight or skipped.
        std::vector<std::size_t> dirty;
        void mark_dirty(std::span<std::size_t const> rows);
        Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
        std::uint64_t                          capacity = 0;
        std::uint64_t                          current_revision = 0;
        std::uint64_t                          previous_revision = 0;
    };

    std::unordered_map<SurfaceKey, PreviousSurface, SurfaceKeyHash> previous_surfaces_;
    std::array<SurfaceSlot, graphics::CommandQueue::slot_count>     surface_slots_;
    std::uint64_t                                                   surface_revision_ = 1;
    std::uint64_t                                                   previous_surface_revision_ = 0;
    // A single row-preserving page patch can complete history by restoring
    // just the erased keys. Empty means the full rebuild path is required.
    std::vector<std::size_t> pending_surface_rows_;
};
} // namespace tajs::renderer
