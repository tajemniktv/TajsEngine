#include "engine/renderer/geometry/render_resources.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/memory/hdr_texture.h"
#include "engine/graphics/memory/static_upload.h"
#include "engine/platform/hdr_image.h"
#include "engine/renderer/transport/ray_acceleration.h"

#include <algorithm>
#include <stdexcept>
#include <unordered_set>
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

RayGeometryBinding RenderResources::ray_geometry(std::span<RayInstanceInput const> const placements) {
    if (placements.empty()) {
        return {};
    }
    if (std::ranges::any_of(placements, [](auto const& input) { return !input.blas; })) {
        throw std::invalid_argument("A ray instance requires a mesh BLAS.");
    }
    for (auto candidate = ray_geometry_.rbegin(); candidate != ray_geometry_.rend(); ++candidate) {
        if (auto resident = candidate->lock();
            resident && std::ranges::all_of(placements, [&](auto const& input) { return resident->atlas->contains(*input.blas); })) {
            return {.buffers = std::move(resident)};
        }
    }

    std::unordered_set<RayBlas const*>          included;
    std::vector<std::shared_ptr<RayBlas const>> meshes;
    auto const                                  include = [&](std::shared_ptr<RayBlas const> const& blas) {
        if (blas && included.insert(blas.get()).second) {
            meshes.push_back(blas);
        }
    };
    for (auto const& input : placements) {
        include(input.blas);
    }
    // Fold in other live render meshes so a new atlas generation serves overlapping views.
    // Meshes held only by an older atlas are excluded from this generation.
    for (auto const& entry : meshes_) {
        if (auto const mesh = entry.second.lock()) {
            include(mesh->blas);
        }
    }

    auto                               atlas = std::make_shared<PackedRayGeometry const>(meshes);
    constexpr auto                     sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    graphics::StaticBufferUpload const uploads[] = {
        {.bytes = std::as_bytes(atlas->triangles()), .final_state = sampled, .name = L"Shared ray geometry"},
        {.bytes = std::as_bytes(atlas->nodes()), .final_state = sampled, .name = L"Shared ray mesh BLAS nodes"}};
    auto buffers = graphics::upload_static_buffers(device_, uploads);
    auto resident = std::make_shared<RenderRayGeometry const>(
        RenderRayGeometry{.atlas = std::move(atlas), .triangles = std::move(buffers[0]), .nodes = std::move(buffers[1])});
    ray_geometry_.push_back(resident);
    return {.buffers = std::move(resident), .uploaded = true};
}

void RenderResources::prune() {
    auto const expired = [](auto const& item) { return item.second.expired(); };
    std::erase_if(meshes_, expired);
    std::erase_if(textures_, expired);
    std::erase_if(environments_, expired);
    std::erase_if(ray_geometry_, [](auto const& geometry) { return geometry.expired(); });
}
} // namespace tajs::renderer
