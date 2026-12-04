#pragma once

#include "engine/graphics/memory/hdr_texture.h"
#include "engine/renderer/emitters/lights.h"
#include "engine/renderer/frame/frame_options.h"
#include "engine/renderer/materials/material_textures.h"
#include "engine/renderer/transport/ray_scene.h"
#include "engine/renderer/visibility/frustum_culling.h"

namespace tajs::renderer {

class ShadowSystem;

struct ScenePublication {
    SceneUploadStats stats;
    bool radiance_changed = false;
};

class RenderScene {
public:
    RenderScene(graphics::Device &graphics, const std::filesystem::path &assets,
                const graphics::DescriptorHeap &srvs, unsigned material_capacity);
    ScenePublication publish(const scene::SceneDocument &document, bool ray_queries, ShadowSystem &shadows);
    void cull(ID3D12GraphicsCommandList &list, const DirectX::XMFLOAT4X4 &view_projection);
    void draw(ID3D12GraphicsCommandList &list, bool use_culling) const;
    bool has_instances() const { return instance_buffer_ != nullptr; }
    bool has_ray_geometry() const { return rays_.has_geometry(); }
    bool ray_ready() const { return rays_.ready(); }
    const scene::Bounds &bounds() const { return world_bounds_; }
    bool has_environment() const { return environment_texture_.resource != nullptr; }
    const scene::Environment &environment() const { return environment_; }

private:
    graphics::Device &graphics_;
    const graphics::DescriptorHeap &srvs_;
    MaterialTextures material_textures_;
    FrustumCulling culling_;
    graphics::SampledTexture environment_texture_;
    scene::Environment environment_;
    scene::Bounds world_bounds_{};
    std::vector<AnalyticLight> lights_;
    RayScene rays_;
    Microsoft::WRL::ComPtr<ID3D12Resource> light_buffer_, local_shadow_matrices_;

    void make_primitive_meshes();
    struct ResidentMesh {
        std::shared_ptr<const RayBlas> blas;
        std::vector<Vertex> corners;
        Microsoft::WRL::ComPtr<ID3D12Resource> vertices, indices;
        D3D12_VERTEX_BUFFER_VIEW vertex_view{};
        D3D12_INDEX_BUFFER_VIEW index_view{};
    };

    ResidentMesh upload_mesh(std::span<const Vertex> vertices, std::span<const std::uint32_t> indices);
    std::array<ResidentMesh, 2> meshes_;
    std::unordered_map<const assets::MeshAsset *, ResidentMesh> imported_meshes_;
    Microsoft::WRL::ComPtr<ID3D12Resource> instance_buffer_;
    std::vector<SceneInstance> instances_;
    std::vector<InstanceData> instance_data_;
    std::vector<CullingBatch> batches_;
};

} // namespace tajs::renderer
