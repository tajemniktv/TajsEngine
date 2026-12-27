#pragma once

#include "engine/assets/mesh_asset.h"
#include "engine/assets/surface_material.h"
#include "engine/assets/image_based_environment.h"
#include "engine/graphics/memory/texture_upload.h"
#include "engine/renderer/frame/compute_pipeline_cache.h"
#include "engine/renderer/transport/ray_build_queue.h"
#include "engine/renderer/transport/gpu_bvh.h"

#include <atomic>
#include <filesystem>
#include <map>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace tajs::renderer {
class Renderer;
class FramePipelineWorker;
struct MaterialMipStream;
struct MaterialCharts;
class ParticleInstanceBuilder;
struct MorphStreams;
struct MorphPipeline;
class PackedRayGeometry;
class PackedVisibilityGeometry;
struct VisibilityUpload;
class RayBlas;
struct RayInstanceInput;

struct MeshRayBuild {
    std::shared_ptr<RayBlas const>         blas;
    std::shared_ptr<RayBlas const>         refitted;
    std::shared_ptr<RayBuildQueue::Ticket> pending;
};

struct MeshPageDirectory;
struct RetiredMeshPage;
struct RenderMesh {
    std::uint64_t                            page_generation = 0;
    bool                                     detail_page = false;
    std::shared_ptr<assets::MeshAsset const> source;
    // UV islands are immutable for this mesh revision. Only a streamed
    // material that actually needs projection builds them.
    std::shared_ptr<MaterialCharts const>                   material_charts{};
    std::array<MeshRayBuild, scene::ray_build_names.size()> ray_builds{};
    MeshRayBuild& ray_build(scene::RayBuildMethod method) { return ray_builds.at(static_cast<std::size_t>(method)); }
    Microsoft::WRL::ComPtr<ID3D12Resource> vertices, indices, previous_vertices;
    D3D12_VERTEX_BUFFER_VIEW               vertex_view;
    D3D12_VERTEX_BUFFER_VIEW               previous_vertex_view;
    D3D12_INDEX_BUFFER_VIEW                index_view;
    D3D12_INDEX_BUFFER_VIEW                coverage_view{};
    // Mesh-local indices are unchanged. Static meshes in an immutable
    // shared allocation bind the entire pool and offset the indexed draw.
    unsigned                      first_index = 0;
    int                           base_vertex = 0;
    bool                          pooled = false;
    std::shared_ptr<MorphStreams> morph_streams{};
    // Local min.xyz, max.xyz immediately follow the tightly packed motion
    // stream. Consumers keep this pose alive and transition vertices for
    // compute reads just as they would for the current position stream.
    [[nodiscard]] D3D12_GPU_VIRTUAL_ADDRESS morph_bounds_address() const {
        return morph_streams ? previous_vertex_view.BufferLocation + previous_vertex_view.SizeInBytes : 0U;
    }
};

using RenderMeshMap = std::unordered_map<assets::MeshAsset const*, std::shared_ptr<RenderMesh>>;

struct RenderTextureKey {
    assets::ImageAsset const*  image;
    assets::TextureColorSpace  color_space;
    assets::TextureCompression compression;
    bool                       mipmaps;
    unsigned                   max_dimension = 0;
    bool operator==(RenderTextureKey const&) const = default;
};

struct RenderTextureKeyHash {
    std::size_t operator()(RenderTextureKey const& key) const noexcept;
};

struct RenderTexture {
    std::shared_ptr<assets::ImageAsset const> source;
    RenderTextureKey                          key;
    graphics::SampledTexture                  texture;
    std::uint64_t                             payload_bytes = 0;
};

struct RenderEnvironment {
    std::shared_ptr<std::vector<std::uint8_t> const>     source;
    graphics::SampledTexture                             texture;
    graphics::SampledTexture                             filtered;
    unsigned                                             peak_count = 0;
    std::shared_ptr<assets::ImageBasedEnvironment const> image_based{};
};

enum class RayAtlasKind { Unified, Static, Deformed };

struct IndexedRayStreams {
    static constexpr unsigned words_per_header = 7;
    // Keep exactly the draw resources referenced by a published lookup table.
    std::unordered_map<assets::MeshAsset const*, std::shared_ptr<RenderMesh const>> meshes;
    std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>>                             resources;
    unsigned                                                                        first_header = 0;
};

struct RenderRayGeometry {
    RayAtlasKind                              kind;
    scene::RayTraversalMethod                 traversal;
    unsigned                                  single_leaves;
    unsigned                                  binary_fallbacks;
    unsigned                                  node_count;
    bool                                      gpu_built = false;
    bool                                      morton = false;
    bool                                      gpu_refitted = false;
    std::vector<unsigned>                     updated_slots;
    bool                                      gpu_unavailable = false;
    bool                                      rigid = false;
    std::vector<scene::RayTraversalMethod>    cpu_layouts;
    std::shared_ptr<CompressedTopology const> compressed;
    // Animated CPU-packed atlases retain only the topology needed to refit.
    GpuBvhWork work;
    // Keyed by the original CPU root. Empty for layouts retaining all offsets.
    std::unordered_map<std::uint32_t, std::uint32_t> gpu_roots;
    std::shared_ptr<PackedRayGeometry const>         atlas;
    Microsoft::WRL::ComPtr<ID3D12Resource>           triangles, nodes;
    Microsoft::WRL::ComPtr<ID3D12Resource>           attributes;
    std::optional<IndexedRayStreams>                 indexed;
};

struct RenderVisibilityGeometry {
    std::shared_ptr<std::atomic_bool>               valid = std::make_shared<std::atomic_bool>(true);
    std::size_t                                     copied_payload_bytes = 0;
    std::size_t                                     copied_meshes = 0;
    std::shared_ptr<PackedVisibilityGeometry const> atlas;
    Microsoft::WRL::ComPtr<ID3D12Resource>          buffer;
};

struct RayAtlasRequest {
    RayAtlasKind                 kind;
    scene::RayBuildSettings      settings;
    std::filesystem::path const& shaders;
    RenderRayGeometry const*     previous = nullptr;
    bool                         defer = false;
    bool                         range_updates = true; // False forces a fresh publication for comparison.
    bool                         allow_indexed = false;
};

struct RayGeometryBinding {
    std::shared_ptr<RenderRayGeometry const> buffers{};
    bool                                     uploaded = false;
    bool                                     pending = false;
    bool                                     background = false;
    RayAtlasUpdateStats                      update{};
};

// One render thread shares immutable uploads across views of the same device. Published views
// hold strong references, and the device's command queue retains in-flight GPU resources.
class RenderResources {
public:
    explicit RenderResources(graphics::Device& device, std::shared_ptr<FramePipelineWorker> pipeline_worker = {})
        : device_(device), pipeline_worker_(std::move(pipeline_worker)) {}

    [[nodiscard]] graphics::Device& device() const { return device_; }
    [[nodiscard]] graphics::SampledTexture const& environment_ggx();
    [[nodiscard]] FramePipelineWorker* pipeline_worker() const { return pipeline_worker_.get(); }
    // The source and its BLAS are owned by the LOD cache and live ray
    // atlases respectively. Never pin raster buffers just to reuse a BLAS.
    [[nodiscard]] std::shared_ptr<RayBlas const> find_rigid_blas(assets::MeshAsset const& source, scene::RayBuildMethod method) const;
    void remember_rigid_blas(std::shared_ptr<assets::MeshAsset const> const& source, std::shared_ptr<RayBlas const> const& blas,
                             bool detail);
    [[nodiscard]] std::shared_ptr<RenderMesh> find_mesh(assets::MeshAsset const& source) const;
    [[nodiscard]] std::shared_ptr<RenderMesh> remember_mesh(std::shared_ptr<assets::MeshAsset const> source,
                                                            Microsoft::WRL::ComPtr<ID3D12Resource>   vertices,
                                                            Microsoft::WRL::ComPtr<ID3D12Resource>   indices,
                                                            Microsoft::WRL::ComPtr<ID3D12Resource>   previous_vertices = {});
    [[nodiscard]] std::shared_ptr<RenderTexture const> find_texture(RenderTextureKey key) const;
    [[nodiscard]] std::shared_ptr<RenderTexture const> remember_texture(RenderTexture texture);
    [[nodiscard]] std::shared_ptr<MaterialMipStream> find_stream(RenderTextureKey key) const;
    void remember_stream(RenderTextureKey key, std::shared_ptr<MaterialMipStream> const& stream);
    [[nodiscard]] std::shared_ptr<RenderEnvironment const>
    environment(std::shared_ptr<std::vector<std::uint8_t> const>     source,
                std::shared_ptr<assets::ImageBasedEnvironment const> image_based = {});
    [[nodiscard]] RayGeometryBinding ray_geometry(std::span<RayInstanceInput const>            placements,
                                                  std::shared_ptr<RayBuildQueue::AtlasTicket>& ticket, RayAtlasRequest const& request);
    [[nodiscard]] RayBuildQueue& ray_build_queue();
    // Record a lazy GPU-local upload into the caller's active list. Cached generations
    // are shared across views and never include transient per-instance transforms.
    [[nodiscard]] std::shared_ptr<RenderVisibilityGeometry const>
    visibility_geometry(ID3D12GraphicsCommandList& list, std::span<std::shared_ptr<assets::MeshAsset const> const> meshes,
                        std::shared_ptr<RenderVisibilityGeometry const> previous = {}, bool streaming = false,
                        VisibilityUpload* upload = nullptr);
    void prune();
    // Called with a UAV destination. Preserves eligibility and shadow error.
    void record_morph_bounds(ID3D12GraphicsCommandList& list, RenderMesh const& mesh, DirectX::XMFLOAT4X4 const& transform,
                             ID3D12Resource& destination, unsigned row);
    std::shared_ptr<RenderMesh> morph_mesh(std::shared_ptr<assets::MeshAsset const> const& source, std::filesystem::path const& shaders);
    ParticleInstanceBuilder& particle_builder(std::filesystem::path const& shaders);

    // Interactive views of this device share published PSOs. Pending jobs and
    // failures belong to the requesting view, so replacing it can cancel safely.
    ComputePipelineCache& compute_pipelines(std::filesystem::path const& shaders) { return compute_pipelines_[shaders]; }
    using FramePipelineCache = std::vector<Microsoft::WRL::ComPtr<ID3D12PipelineState>>;
    FramePipelineCache& frame_pipelines(std::filesystem::path const& shaders) { return frame_pipelines_[shaders]; }

private:
    friend class MeshPageCache;
    friend class Renderer;
    // Render-thread identity only. Clearing focus never releases a reader.
    Renderer const*                   focused_view_ = nullptr;
    std::unordered_set<std::uint64_t> focused_pages_;
    struct PageAlias {
        std::weak_ptr<assets::MeshAsset const> input, canonical;
    };
    std::unordered_map<assets::MeshAsset const*, PageAlias>                      page_aliases_;
    std::unordered_multimap<std::size_t, std::weak_ptr<assets::MeshAsset const>> page_sources_;
    std::shared_ptr<assets::MeshAsset const> page_source(std::shared_ptr<assets::MeshAsset const> const& input);
    // Render-thread index. Active draws own their directory and allocations.
    std::unordered_map<assets::MeshAsset const*, std::weak_ptr<MeshPageDirectory>> page_directories_;
    std::shared_ptr<RetiredMeshPage>                                               retired_page_;
    std::uint64_t                                                                  next_page_generation_ = 1;
    std::map<std::filesystem::path, std::shared_ptr<MorphPipeline>>                morph_pipelines_;
    std::unordered_map<assets::MeshAsset const*, std::weak_ptr<MorphStreams>>      morph_streams_;
    std::map<std::filesystem::path, std::shared_ptr<ParticleInstanceBuilder>>      particle_builders_;
    std::map<std::filesystem::path, ComputePipelineCache>                          compute_pipelines_;
    std::map<std::filesystem::path, FramePipelineCache>                            frame_pipelines_;
    std::map<std::filesystem::path, std::shared_ptr<GpuBvhBuilder>>                gpu_bvh_builders_;

    graphics::Device&                    device_;
    graphics::SampledTexture             environment_ggx_;
    std::shared_ptr<FramePipelineWorker> pipeline_worker_;
    void retain_rigid_detail(RayAtlasInput& input, PackedRayGeometry const& prior, scene::RayBuildMethod method, bool paged) const;
    struct RigidSource {
        std::weak_ptr<assets::MeshAsset const>                                  source;
        std::array<std::weak_ptr<RayBlas const>, scene::ray_build_names.size()> builds;
        bool                                                                    detail = false;
    };
    std::unordered_map<assets::MeshAsset const*, RigidSource>                                      rigid_sources_;
    std::unordered_map<assets::MeshAsset const*, std::weak_ptr<RenderMesh>>                        meshes_;
    std::unordered_map<RenderTextureKey, std::weak_ptr<RenderTexture const>, RenderTextureKeyHash> textures_;
    std::unordered_map<RenderTextureKey, std::weak_ptr<MaterialMipStream>, RenderTextureKeyHash>   streams_;
    std::unordered_map<std::vector<std::uint8_t> const*, std::weak_ptr<RenderEnvironment const>>   environments_;
    std::vector<std::weak_ptr<RenderVisibilityGeometry const>>                                     visibility_geometry_;
    std::vector<std::weak_ptr<RenderRayGeometry const>>                                            ray_geometry_;
    std::vector<std::weak_ptr<RayBuildQueue::AtlasTicket>>                                         pending_atlases_;
    std::unique_ptr<RayBuildQueue>                                                                 ray_build_queue_;
};
} // namespace tajs::renderer
