#include "engine/renderer/geometry/render_resources.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/memory/hdr_texture.h"
#include "engine/platform/hdr_image.h"

#include <utility>

namespace tajs::renderer {
std::size_t RenderTextureKeyHash::operator()(RenderTextureKey const& key) const noexcept {
    return std::hash<assets::ImageAsset const*>{}(key.image) ^ (static_cast<std::size_t>(key.color_space) << 1) ^
           (static_cast<std::size_t>(key.compression) << 2) ^ (key.mipmaps ? 1U : 0U);
}

std::shared_ptr<RenderMesh> RenderResources::find_mesh(assets::MeshAsset const& source) const {
    auto const found = meshes_.find(&source);
    return found == meshes_.end() ? nullptr : found->second.lock();
}

std::shared_ptr<RenderMesh> RenderResources::remember_mesh(std::shared_ptr<assets::MeshAsset const> source,
                                                           Microsoft::WRL::ComPtr<ID3D12Resource>   vertices,
                                                           Microsoft::WRL::ComPtr<ID3D12Resource>   indices) {
    auto mesh = std::make_shared<RenderMesh>(RenderMesh{
        .source = std::move(source),
        .blas = {},
        .vertices = vertices,
        .indices = indices,
        .vertex_view = {.BufferLocation = vertices->GetGPUVirtualAddress(),
                        .SizeInBytes = static_cast<UINT>(vertices->GetDesc().Width),
                        .StrideInBytes = graphics::d3d_uint<sizeof(assets::MeshVertex)>()},
        .index_view = {.BufferLocation = indices->GetGPUVirtualAddress(),
                       .SizeInBytes = static_cast<UINT>(indices->GetDesc().Width),
                       .Format = DXGI_FORMAT_R32_UINT},
    });
    meshes_.insert_or_assign(mesh->source.get(), mesh);
    return mesh;
}

std::shared_ptr<RenderTexture const> RenderResources::find_texture(RenderTextureKey key) const {
    auto const found = textures_.find(key);
    return found == textures_.end() ? nullptr : found->second.lock();
}

std::shared_ptr<RenderTexture const> RenderResources::remember_texture(RenderTexture texture) {
    auto resident = std::make_shared<RenderTexture const>(std::move(texture));
    textures_.insert_or_assign(resident->key, resident);
    return resident;
}

std::shared_ptr<RenderEnvironment const> RenderResources::environment(std::shared_ptr<std::vector<std::uint8_t> const> source) {
    if (auto const found = environments_.find(source.get()); found != environments_.end()) {
        if (auto resident = found->second.lock()) {
            return resident;
        }
    }
    auto const image = platform::decode_radiance_hdr(*source);
    auto       resident = std::make_shared<RenderEnvironment const>(
        RenderEnvironment{.source = std::move(source), .texture = graphics::upload_hdr_texture(device_, image, L"Scene HDR environment")});
    environments_.insert_or_assign(resident->source.get(), resident);
    return resident;
}

void RenderResources::prune() {
    auto const expired = [](auto const& item) { return item.second.expired(); };
    std::erase_if(meshes_, expired);
    std::erase_if(textures_, expired);
    std::erase_if(environments_, expired);
}
} // namespace tajs::renderer
