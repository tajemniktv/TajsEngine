#pragma once

#include "engine/assets/mesh_asset.h"
#include "engine/assets/surface_material.h"
#include "engine/graphics/memory/texture_upload.h"

#include <span>
#include <unordered_map>
#include <vector>

namespace tajs::renderer {
class PackedRayGeometry;
class RayBlas;
struct RayInstanceInput;

struct RenderMesh {
    std::shared_ptr<assets::MeshAsset const> source;
    std::shared_ptr<RayBlas const>           blas;
    Microsoft::WRL::ComPtr<ID3D12Resource>   vertices, indices;
    D3D12_VERTEX_BUFFER_VIEW                 vertex_view;
    D3D12_INDEX_BUFFER_VIEW                  index_view;
};

struct RenderTextureKey {
    assets::ImageAsset const*  image;
    assets::TextureColorSpace  color_space;
    assets::TextureCompression compression;
    bool                       mipmaps;
    bool operator==(RenderTextureKey const&) const = default;
};

struct RenderTextureKeyHash {
    std::size_t operator()(RenderTextureKey const& key) const noexcept;
};

struct RenderTexture {
    std::shared_ptr<assets::ImageAsset const> source;
    RenderTextureKey                          key;
    graphics::SampledTexture                  texture;
};

struct RenderEnvironment {
    std::shared_ptr<std::vector<std::uint8_t> const> source;
    graphics::SampledTexture                         texture;
};

struct RenderRayGeometry {
    std::shared_ptr<PackedRayGeometry const> atlas;
    Microsoft::WRL::ComPtr<ID3D12Resource>   triangles, nodes;
};

struct RayGeometryBinding {
    std::shared_ptr<RenderRayGeometry const> buffers;
    bool                                     uploaded = false;
};

// One render thread shares immutable uploads across views of the same device. Published views
// hold strong references, and the device's command queue retains in-flight GPU resources.
class RenderResources {
public:
    explicit RenderResources(graphics::Device& device) : device_(device) {}

    [[nodiscard]] graphics::Device& device() const { return device_; }
    [[nodiscard]] std::shared_ptr<RenderMesh> find_mesh(assets::MeshAsset const& source) const;
    [[nodiscard]] std::shared_ptr<RenderMesh> remember_mesh(std::shared_ptr<assets::MeshAsset const> source,
                                                            Microsoft::WRL::ComPtr<ID3D12Resource>   vertices,
                                                            Microsoft::WRL::ComPtr<ID3D12Resource>   indices);
    [[nodiscard]] std::shared_ptr<RenderTexture const> find_texture(RenderTextureKey key) const;
    [[nodiscard]] std::shared_ptr<RenderTexture const> remember_texture(RenderTexture texture);
    [[nodiscard]] std::shared_ptr<RenderEnvironment const> environment(std::shared_ptr<std::vector<std::uint8_t> const> source);
    [[nodiscard]] RayGeometryBinding ray_geometry(std::span<RayInstanceInput const> placements);
    void prune();

private:
    graphics::Device&                                                                              device_;
    std::unordered_map<assets::MeshAsset const*, std::weak_ptr<RenderMesh>>                        meshes_;
    std::unordered_map<RenderTextureKey, std::weak_ptr<RenderTexture const>, RenderTextureKeyHash> textures_;
    std::unordered_map<std::vector<std::uint8_t> const*, std::weak_ptr<RenderEnvironment const>>   environments_;
    std::vector<std::weak_ptr<RenderRayGeometry const>>                                            ray_geometry_;
};
} // namespace tajs::renderer
