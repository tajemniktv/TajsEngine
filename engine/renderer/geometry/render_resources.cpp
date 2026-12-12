#include "engine/renderer/geometry/render_resources.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/memory/hdr_texture.h"
#include "engine/graphics/memory/static_upload.h"
#include "engine/platform/hdr_image.h"
#include "engine/renderer/transport/ray_acceleration.h"
#include "engine/renderer/transport/ray_layout.h"
#include "engine/renderer/visibility/visibility_geometry.h"
#include "engine/graphics/resources/resource.h"

#include <algorithm>
#include <cstring>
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
                                                           Microsoft::WRL::ComPtr<ID3D12Resource>   indices,
                                                           Microsoft::WRL::ComPtr<ID3D12Resource>   previous_vertices) {
    auto mesh = std::make_shared<RenderMesh>(RenderMesh{
        .source = std::move(source),
        .vertices = vertices,
        .indices = indices,
        .previous_vertices = previous_vertices,
        .vertex_view = {.BufferLocation = vertices->GetGPUVirtualAddress(),
                        .SizeInBytes = static_cast<UINT>(vertices->GetDesc().Width),
                        .StrideInBytes = graphics::d3d_uint<sizeof(assets::MeshVertex)>()},
        .previous_vertex_view = {.BufferLocation =
                                     previous_vertices ? previous_vertices->GetGPUVirtualAddress() : vertices->GetGPUVirtualAddress(),
                                 .SizeInBytes = static_cast<UINT>((previous_vertices ? previous_vertices : vertices)->GetDesc().Width),
                                 .StrideInBytes = previous_vertices ? graphics::d3d_uint<sizeof(DirectX::XMFLOAT3)>()
                                                                    : graphics::d3d_uint<sizeof(assets::MeshVertex)>()},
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

std::shared_ptr<RenderEnvironment const> RenderResources::environment(std::shared_ptr<std::vector<std::uint8_t> const>     source,
                                                                      std::shared_ptr<assets::ImageBasedEnvironment const> image_based) {
    if (auto const found = environments_.find(source.get()); found != environments_.end()) {
        if (auto resident = found->second.lock(); resident && resident->image_based == image_based) {
            return resident;
        }
    }
    if (image_based) {
        assets::validate_image_based_environment(*image_based);
    }
    auto texture = image_based ? graphics::upload_hdr_texture_mips(device_, image_based->radiance_mips, L"Authored image-based environment")
                               : graphics::upload_hdr_texture(device_, platform::decode_hdr_image(*source), L"Scene HDR environment");
    auto resident = std::make_shared<RenderEnvironment const>(
        RenderEnvironment{.source = std::move(source), .texture = std::move(texture), .image_based = std::move(image_based)});
    environments_.insert_or_assign(resident->source.get(), resident);
    return resident;
}

RayBuildQueue& RenderResources::ray_build_queue() {
    if (!ray_build_queue_) {
        ray_build_queue_ = std::make_unique<RayBuildQueue>();
    }
    return *ray_build_queue_;
}

RayGeometryBinding RenderResources::ray_geometry(std::span<RayInstanceInput const> const placements, RayAtlasKind kind,
                                                 scene::RayBuildSettings settings) {
    bool const deformed = kind == RayAtlasKind::Deformed;
    bool const separate = deformed || settings.split_triangles;
    auto const needed = [deformed](auto const& input) { return input.blas && input.deformed == deformed; };
    if (std::ranges::none_of(placements, needed)) {
        return {};
    }
    for (auto candidate = ray_geometry_.rbegin(); candidate != ray_geometry_.rend(); ++candidate) {
        if (auto resident = candidate->lock();
            resident && resident->kind == kind && resident->traversal == settings.traversal &&
            (resident->attributes != nullptr) == separate &&
            std::ranges::all_of(placements, [&](auto const& input) { return !needed(input) || resident->atlas->contains(*input.blas); })) {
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
        if (needed(input)) {
            include(input.blas);
        }
    }
    // Fold in other live render meshes so a new atlas generation serves overlapping views.
    // Meshes held only by an older atlas are excluded from this generation.
    // Keep retired poses out of new dynamic generations.
    if (!deformed) {
        for (auto const& entry : meshes_) {
            if (auto const mesh = entry.second.lock(); mesh && (kind == RayAtlasKind::Unified || !mesh->source->deformation_active)) {
                include(mesh->ray_build(settings.build).blas);
            }
        }
    }

    auto              atlas = std::make_shared<PackedRayGeometry const>(meshes);
    PackedGpuRayNodes alternate;
    auto              nodes = atlas->nodes();
    if (settings.traversal != scene::RayTraversalMethod::Binary) {
        alternate = gpu_ray_nodes(*atlas, settings.traversal);
        nodes = alternate.nodes;
    }
    // Determine actual layouts once per uploaded generation. Single-leaf
    // meshes need no traversal, even when a wide layout was requested.
    unsigned single_leaves = 0, binary_fallbacks = 0;
    for (auto const& mesh : atlas->meshes()) {
        auto const  binary_root = atlas->root(*mesh);
        auto const& root = nodes[alternate.roots.empty() ? binary_root : alternate.roots.at(binary_root)];
        if ((root.right_or_count & ray_bvh_leaf_flag) != 0U) {
            ++single_leaves;
        } else if (settings.traversal != scene::RayTraversalMethod::Binary &&
                   gpu_ray_traversal(root) == scene::RayTraversalMethod::Binary) {
            ++binary_fallbacks;
        }
    }
    constexpr auto         sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    auto                   triangles = std::as_bytes(atlas->triangles());
    std::vector<std::byte> positions;
    std::vector<std::byte> attributes;
    if (separate) {
        positions.resize(atlas->triangles().size() * ray_vertex_stride);
        attributes.resize(atlas->triangles().size() * ray_attribute_stride);
        for (std::size_t index = 0; index < atlas->triangles().size(); ++index) {
            auto const* record = triangles.data() + index * sizeof(RayGeometryTriangle);
            std::memcpy(positions.data() + index * ray_vertex_stride, record, ray_vertex_stride);
            std::memcpy(attributes.data() + index * ray_attribute_stride, record + ray_vertex_stride, ray_attribute_stride);
        }
        triangles = positions;
    }
    graphics::StaticBufferUpload const uploads[] = {{.bytes = triangles,
                                                     .final_state = sampled,
                                                     .name = deformed ? L"Ray pose vertices" : L"Shared ray geometry",
                                                     .subsystem = graphics::MemorySubsystem::RayTracing},
                                                    {.bytes = std::as_bytes(nodes),
                                                     .final_state = sampled,
                                                     .name = deformed ? L"Ray pose BLAS nodes" : L"Shared ray mesh BLAS nodes",
                                                     .subsystem = graphics::MemorySubsystem::RayTracing},
                                                    {.bytes = attributes,
                                                     .final_state = sampled,
                                                     .name = deformed ? L"Ray pose attributes" : L"Shared ray attributes",
                                                     .subsystem = graphics::MemorySubsystem::RayTracing}};
    auto                               buffers = graphics::upload_static_buffers(device_, std::span(uploads).first(separate ? 3U : 2U));
    auto                               resident = std::make_shared<RenderRayGeometry const>(RenderRayGeometry{
        .kind = kind,
        .traversal = settings.traversal,
        .single_leaves = single_leaves,
        .binary_fallbacks = binary_fallbacks,
        .node_count = static_cast<unsigned>(nodes.size()),
        .gpu_roots = nodes.size() < atlas->nodes().size() ? std::move(alternate.roots) : std::unordered_map<std::uint32_t, std::uint32_t>{},
        .atlas = std::move(atlas),
        .triangles = std::move(buffers[0]),
        .nodes = std::move(buffers[1]),
        .attributes = separate ? std::move(buffers[2]) : Microsoft::WRL::ComPtr<ID3D12Resource>{}});
    ray_geometry_.push_back(resident);
    return {.buffers = std::move(resident), .uploaded = true};
}

std::shared_ptr<RenderVisibilityGeometry const>
RenderResources::visibility_geometry(ID3D12GraphicsCommandList&                                      list,
                                     std::span<std::shared_ptr<assets::MeshAsset const> const> const meshes) {
    if (meshes.empty()) {
        return {};
    }
    for (auto candidate = visibility_geometry_.rbegin(); candidate != visibility_geometry_.rend(); ++candidate) {
        if (auto resident = candidate->lock();
            resident && std::ranges::all_of(meshes, [&](auto const& mesh) { return resident->atlas->contains(*mesh); })) {
            return resident;
        }
    }
    auto atlas = std::make_shared<PackedVisibilityGeometry const>(meshes);
    auto buffer = graphics::create_buffer(device_.native(), atlas->bytes().size(), D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON,
                                          L"Shared visibility geometry", graphics::MemorySubsystem::Visibility);
    // A dedicated staging allocation is safe even when several views prepare new
    // atlases in one command list. The general staging arena is submission-scoped.
    auto            staging = device_.upload(atlas->bytes());
    ID3D12Resource* resources[]{buffer.Get(), staging.Get()};
    device_.retain_upload_targets(resources);
    list.CopyBufferRegion(buffer.Get(), 0U, staging.Get(), 0U, atlas->bytes().size());
    graphics::Device::transition(list, *buffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    auto resident =
        std::make_shared<RenderVisibilityGeometry const>(RenderVisibilityGeometry{.atlas = std::move(atlas), .buffer = std::move(buffer)});
    visibility_geometry_.push_back(resident);
    return resident;
}

void RenderResources::prune() {
    auto const expired = [](auto const& item) { return item.second.expired(); };
    std::erase_if(meshes_, expired);
    std::erase_if(textures_, expired);
    std::erase_if(environments_, expired);
    std::erase_if(visibility_geometry_, [](auto const& geometry) { return geometry.expired(); });
    std::erase_if(ray_geometry_, [](auto const& geometry) { return geometry.expired(); });
}
} // namespace tajs::renderer
