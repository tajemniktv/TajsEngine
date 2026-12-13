#include "engine/renderer/geometry/render_resources.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/memory/hdr_texture.h"
#include "engine/graphics/memory/static_upload.h"
#include "engine/platform/hdr_image.h"
#include "engine/renderer/transport/gpu_bvh.h"
#include "engine/renderer/transport/ray_acceleration.h"
#include "engine/renderer/transport/ray_layout.h"
#include "engine/renderer/visibility/visibility_geometry.h"
#include "engine/graphics/resources/resource.h"

#include <algorithm>
#include <stdexcept>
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

RayGeometryBinding RenderResources::ray_geometry(std::span<RayInstanceInput const> const      placements,
                                                 std::shared_ptr<RayBuildQueue::AtlasTicket>& ticket, RayAtlasRequest const& request) {
    auto const& [kind, settings, shaders, previous, defer] = request;
    auto const gpu_requested = settings.gpu_binary && scene::supports_gpu_build(settings.traversal);
    auto const compressed = settings.traversal == scene::RayTraversalMethod::Compressed8;
    auto const partitioned = gpu_requested && (compressed || settings.build != scene::RayBuildMethod::Morton);
    bool const deformed = kind == RayAtlasKind::Deformed;
    bool const separate = deformed || settings.split_triangles;
    auto const needed = [deformed](auto const& input) { return input.blas && input.deformed == deformed; };
    if (std::ranges::none_of(placements, needed)) {
        ticket.reset();
        return {};
    }
    for (auto candidate = ray_geometry_.rbegin(); candidate != ray_geometry_.rend(); ++candidate) {
        if (auto resident = candidate->lock();
            resident && resident->kind == kind && resident->traversal == settings.traversal &&
            (resident->attributes != nullptr) == separate &&
            (resident->gpu_built || resident->compressed) == (gpu_requested && gpu_bvh_supported(*resident->atlas)) &&
            std::ranges::all_of(placements, [&](auto const& input) { return !needed(input) || resident->atlas->contains(*input.blas); })) {
            ticket.reset();
            return {.buffers = std::move(resident)};
        }
    }

    // A view owns its pending work. Reuse an in-flight superset across views,
    // transforms and material edits. Only the render thread consumes the future.
    auto const matches = [&](RayBuildQueue::AtlasTicket const& candidate) {
        auto const& input = candidate.input;
        return candidate.result.valid() && input.traversal == settings.traversal && input.separate == separate &&
               input.partitioned == partitioned &&
               std::ranges::all_of(placements, [&](auto const& row) { return !needed(row) || input.included.contains(row.blas.get()); });
    };
    if (ticket && !matches(*ticket)) {
        ticket.reset();
    }
    if (!ticket && !deformed) {
        for (auto const& weak : pending_atlases_) {
            if (auto candidate = weak.lock(); candidate && matches(*candidate)) {
                ticket = std::move(candidate);
                break;
            }
        }
    }

    PreparedRayAtlas packed;
    bool const       background = ticket != nullptr;
    if (ticket) {
        if (defer && !ticket->ready()) {
            return {.pending = true};
        }
        auto completed = std::move(ticket);
        packed = completed->result.get();
    } else {
        RayAtlasInput input{.traversal = settings.traversal, .separate = separate, .partitioned = partitioned};
        if (compressed && gpu_requested && previous && previous->kind == kind && previous->compressed) {
            input.previous = previous->atlas;
            input.previous_compressed = previous->compressed->partitions;
        }
        for (auto const& row : placements) {
            if (needed(row)) {
                input.include(row.blas);
            }
        }
        // Fold in other live render meshes so a new atlas generation serves overlapping views.
        // Meshes held only by an older atlas are excluded from this generation.
        if (!deformed && !gpu_requested) {
            for (auto const& entry : meshes_) {
                if (auto const mesh = entry.second.lock(); mesh && (kind == RayAtlasKind::Unified || !mesh->source->deformation_active)) {
                    input.include(mesh->ray_build(settings.build).blas);
                }
            }
        }
        if (defer) {
            ticket = ray_build_queue().submit_atlas(std::move(input));
            if (ticket) {
                pending_atlases_.push_back(ticket);
            }
            // Backpressure also defers the entire publication.
            return {.pending = true};
        }
        packed = input.pack();
    }

    auto&                        atlas = packed.atlas;
    auto&                        alternate = packed.alternate;
    auto const                   nodes = packed.nodes();
    auto const                   triangles = packed.triangle_bytes();
    auto const&                  attributes = packed.attributes;
    constexpr auto               sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    graphics::StaticBufferUpload uploads[] = {{.bytes = triangles,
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
    // GPU builds use the packed triangle order for stable primitive identities.
    // Upload only the triangle payload in this case, retaining the CPU tree for queries.
    bool const gpu = gpu_requested && gpu_bvh_supported(*atlas);
    bool const refit = gpu && previous && previous->gpu_built && previous->kind == kind && previous->traversal == settings.traversal &&
                       (compressed ? previous->compressed && previous->compressed->partitions == packed.compressed
                                   : gpu_bvh_can_refit(*previous->atlas, *atlas));
    if (gpu && separate) {
        uploads[1] = uploads[2];
    }
    auto         buffers = graphics::upload_static_buffers(device_, std::span(uploads).first(1U + unsigned(separate) + unsigned(!gpu)));
    GpuBvhResult built;
    if (gpu) {
        auto& builder = gpu_bvh_builders_[shaders];
        if (!builder) {
            builder = std::make_shared<GpuBvhBuilder>(device_, shaders);
        }
        if (compressed) {
            built = builder->build_compressed(*atlas, *buffers.front().Get(), separate, packed.compressed,
                                              refit ? previous->compressed : nullptr);
        } else {
            built = builder->build(*atlas, *buffers.front().Get(), separate, refit ? previous->nodes.Get() : nullptr,
                                   partitioned ? &packed.partitions : nullptr);
        }
    } else {
        built.node_count = static_cast<unsigned>(nodes.size());
        built.work.node_upload_bytes = nodes.size_bytes();
        built.nodes = std::move(buffers[1]);
        if (nodes.size() < atlas->nodes().size()) {
            built.roots = std::move(alternate.roots);
        }
    }
    std::vector<scene::RayTraversalMethod> cpu_layouts;
    if (!gpu && !alternate.nodes.empty()) {
        auto const& roots = built.roots.empty() ? alternate.roots : built.roots;
        cpu_layouts.reserve(atlas->meshes().size());
        for (auto const& mesh : atlas->meshes())
            cpu_layouts.push_back(gpu_ray_traversal(nodes[roots.at(atlas->root(*mesh))]));
    }
    auto resident = std::make_shared<RenderRayGeometry const>(
        RenderRayGeometry{.kind = kind,
                          .traversal = settings.traversal,
                          .single_leaves = packed.single_leaves,
                          .binary_fallbacks = packed.binary_fallbacks,
                          .node_count = built.node_count,
                          .gpu_built = built.work.dispatches != 0,
                          .gpu_refitted = refit,
                          .gpu_unavailable = gpu_requested && !gpu,
                          .cpu_layouts = std::move(cpu_layouts),
                          .compressed = std::move(built.compressed),
                          .work = built.work,
                          .gpu_roots = std::move(built.roots),
                          .atlas = std::move(atlas),
                          .triangles = std::move(buffers[0]),
                          .nodes = std::move(built.nodes),
                          .attributes = separate ? std::move(buffers.back()) : Microsoft::WRL::ComPtr<ID3D12Resource>{}});
    ray_geometry_.push_back(resident);
    return {.buffers = std::move(resident), .uploaded = true, .background = background};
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
    std::erase_if(pending_atlases_, [](auto const& ticket) { return ticket.expired(); });
    std::erase_if(ray_geometry_, [](auto const& geometry) { return geometry.expired(); });
}
} // namespace tajs::renderer
