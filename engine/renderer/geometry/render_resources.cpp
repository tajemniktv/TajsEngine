#include "engine/renderer/geometry/render_resources.h"
#include "engine/renderer/geometry/vertex_stream.h"
#include "engine/renderer/geometry/mesh_pages.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/memory/hdr_texture.h"
#include "engine/graphics/memory/admission.h"
#include "engine/graphics/memory/static_upload.h"
#include "engine/platform/hdr_image.h"
#include "engine/renderer/emitters/environment_filter.h"
#include "engine/renderer/materials/environment_ggx.h"
#include "engine/renderer/transport/gpu_bvh.h"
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
graphics::SampledTexture const& RenderResources::environment_ggx() {
    if (!environment_ggx_.resource) {
        static const auto table = integrate_environment_ggx();
        environment_ggx_ = graphics::upload_hdr_texture_mips(device_, std::span(&table, 1), L"Environment GGX response");
    }
    return environment_ggx_;
}

std::size_t RenderTextureKeyHash::operator()(RenderTextureKey const& key) const noexcept {
    return std::hash<assets::ImageAsset const*>{}(key.image) ^ (static_cast<std::size_t>(key.color_space) << 1) ^
           (static_cast<std::size_t>(key.compression) << 2) ^ (key.mipmaps ? 1U : 0U) ^ (static_cast<std::size_t>(key.max_dimension) << 8);
}

std::shared_ptr<RayBlas const> RenderResources::find_rigid_blas(assets::MeshAsset const& source, scene::RayBuildMethod method) const {
    auto const it = rigid_sources_.find(&source);
    if (it == rigid_sources_.end() || it->second.source.expired())
        return {};
    return it->second.builds.at(static_cast<size_t>(method)).lock();
}

void RenderResources::remember_rigid_blas(std::shared_ptr<assets::MeshAsset const> const& source,
                                          std::shared_ptr<RayBlas const> const& blas, bool detail) {
    if (!blas || source->deformation_active || blas->refit_count())
        return;
    auto& entry = rigid_sources_[source.get()];
    if (entry.source.expired())
        entry = RigidSource{.source = source, .builds = {}};
    entry.detail |= detail;
    entry.builds.at(static_cast<size_t>(blas->build_method())) = blas;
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

std::shared_ptr<MaterialMipStream> RenderResources::find_stream(RenderTextureKey key) const {
    auto const found = streams_.find(key);
    return found == streams_.end() ? nullptr : found->second.lock();
}

void RenderResources::remember_stream(RenderTextureKey key, std::shared_ptr<MaterialMipStream> const& stream) {
    streams_.insert_or_assign(key, stream);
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
    graphics::SampledTexture texture, filtered;
    unsigned                 peak_count = 0;
    if (image_based) {
        assets::validate_image_based_environment(*image_based);
        texture = graphics::upload_hdr_texture_mips(device_, image_based->radiance_mips, L"Authored image-based environment");
    } else {
        auto image = platform::decode_hdr_image(*source);
        // Preserve full-resolution radiance for background and transport misses.
        texture = graphics::upload_hdr_texture_mips(device_, std::span(&image, 1), L"Scene HDR environment");
        if (!std::equal(image.pixels.begin() + 4, image.pixels.end(), image.pixels.begin())) {
            auto const lobes = filter_environment(image, peak_count);
            filtered = graphics::upload_hdr_texture_mips(device_, std::span(&lobes, 1), L"Filtered HDR lighting");
        }
    }
    auto resident = std::make_shared<RenderEnvironment const>(RenderEnvironment{.source = std::move(source),
                                                                                .texture = std::move(texture),
                                                                                .filtered = std::move(filtered),
                                                                                .peak_count = peak_count,
                                                                                .image_based = std::move(image_based)});
    environments_.insert_or_assign(resident->source.get(), resident);
    return resident;
}

RayBuildQueue& RenderResources::ray_build_queue() {
    if (!ray_build_queue_) {
        ray_build_queue_ = std::make_unique<RayBuildQueue>();
    }
    return *ray_build_queue_;
}

// Keep recently displaced rigid LODs in the same immutable atlas. Only
// current placements enter the TLAS. Revisit a cut by rebinding roots.
void RenderResources::retain_rigid_detail(RayAtlasInput& input, PackedRayGeometry const& prior, scene::RayBuildMethod method,
                                          bool paged) const {
    if (!device_.optional_resources_enabled())
        return;
    size_t active = 0, shared = 0;
    for (auto const& mesh : input.meshes) {
        active += mesh->triangles().size_bytes();
        if (prior.contains(*mesh))
            ++shared;
    }
    if (!shared)
        return;
    // Leave single equal-sized edits to the range patch path.
    if (prior.meshes().size() == input.meshes.size() && shared + 1 == input.meshes.size()) {
        auto const& old = *std::ranges::find_if(prior.meshes(), [&](auto const& m) { return !input.included.contains(m.get()); });
        auto const& incoming = *std::ranges::find_if(input.meshes, [&](auto const& m) { return !prior.contains(*m); });
        if (old->triangles().size() == incoming->triangles().size())
            return;
    }
    // Budget the incoming payload plus node and transient build headroom.
    auto const budget = device_.video_memory_budget();
    if (!budget || budget->budget_bytes <= budget->usage_bytes)
        return;
    // DXGI already includes the old generation and queued retirements.
    // Reserve the incoming active cut first. Charge the optional cap for
    // triangle payload, node backing and temporary build headroom together.
    auto const       available = budget->budget_bytes - budget->usage_bytes;
    constexpr size_t growth_factor = 3;
    if (available / growth_factor <= active)
        return;
    size_t spare = std::min<size_t>(
        {16U * 1024U * 1024U, active / 2, available / growth_factor - active, device_.optional_growth_limit() / growth_factor});
    if (!spare)
        return;
    std::unordered_set<RayBlas const*> live;
    bool                               detail = paged;
    for (auto const& [key, entry] : rigid_sources_) {
        if (entry.source.expired())
            continue;
        if (auto mesh = entry.builds.at(static_cast<size_t>(method)).lock()) {
            live.insert(mesh.get());
            detail |= entry.detail && (input.included.contains(mesh.get()) || prior.contains(*mesh));
        }
    }
    if (!detail)
        return;
    for (auto const& mesh : prior.meshes()) {
        if (!live.contains(mesh.get()) || input.included.contains(mesh.get()))
            continue;
        auto const bytes = mesh->triangles().size_bytes();
        if (bytes > spare)
            continue;
        input.include(mesh);
        spare -= bytes;
    }
}

RayGeometryBinding RenderResources::ray_geometry(std::span<RayInstanceInput const> const      placements,
                                                 std::shared_ptr<RayBuildQueue::AtlasTicket>& ticket, RayAtlasRequest const& request) {
    auto const& [kind, settings, shaders, previous, defer, range_updates] = request;
    auto const gpu_requested = settings.gpu_binary && scene::supports_gpu_build(settings.traversal);
    auto const compressed = settings.traversal == scene::RayTraversalMethod::Compressed8;
    auto const partitioned = gpu_requested && (compressed || settings.build != scene::RayBuildMethod::Morton);
    bool const morton = gpu_requested && !partitioned;
    bool const deformed = kind == RayAtlasKind::Deformed;
    bool const separate = deformed || settings.split_triangles;
    auto const needed = [deformed](auto const& input) { return input.blas && input.deformed == deformed; };
    if (std::ranges::none_of(placements, needed)) {
        ticket.reset();
        return {};
    }
    bool const paged = std::ranges::any_of(placements, [&](auto const& row) { return needed(row) && row.detail_page; });
    bool const rigid = !deformed && std::ranges::none_of(placements, [&](auto const& input) { return needed(input) && input.animated; });
    bool const compatible = previous && previous->kind == kind && previous->gpu_built && previous->traversal == settings.traversal &&
                            (previous->attributes != nullptr) == separate && gpu_requested && previous->morton == morton;
    auto       reason = !previous                                     ? RayAtlasReason::Initial
                        : !range_updates                              ? RayAtlasReason::Forced
                        : (!rigid || !previous->rigid) && !compatible ? RayAtlasReason::Animated
                        : !compatible                                 ? RayAtlasReason::Builder
                                                                      : RayAtlasReason::None;
    auto       capacity = [](RenderRayGeometry const& bound) {
        return bound.atlas->triangles().size_bytes() + bound.node_count * sizeof(RayBvhNode);
    };
    constexpr size_t spare_limit = 16U * 1024U * 1024U;
    auto             slack = [&](PackedRayGeometry const& atlas) {
        if (atlas.meshes().size() == 1U)
            return std::size_t{};
        std::unordered_set<RayBlas const*> used;
        std::size_t                        remaining = atlas.triangles().size_bytes();
        for (auto const& row : placements)
            if (needed(row) && used.insert(row.blas.get()).second)
                remaining -= row.blas->triangles().size_bytes();
        return remaining;
    };
    for (auto candidate = ray_geometry_.rbegin(); range_updates && candidate != ray_geometry_.rend(); ++candidate) {
        if (auto resident = candidate->lock();
            resident && resident->morton == morton && resident->kind == kind && resident->traversal == settings.traversal &&
            (resident->attributes != nullptr) == separate &&
            (resident->gpu_built || resident->compressed) == (gpu_requested && gpu_bvh_supported(*resident->atlas)) &&
            std::ranges::all_of(placements, [&](auto const& input) { return !needed(input) || resident->atlas->contains(*input.blas); })) {
            auto const unused = slack(*resident->atlas);
            if ((paged && unused && (!rigid || unused > spare_limit || unused > resident->atlas->triangles().size_bytes() / 3U)) ||
                (partitioned && rigid && resident->rigid && unused > resident->atlas->triangles().size_bytes() / 2U)) {
                reason = RayAtlasReason::Fragmentation;
                continue;
            }
            auto const bytes = capacity(*resident);
            ticket.reset();
            return {.buffers = std::move(resident),
                    .update = {.action = RayAtlasAction::Reuse, .capacity_bytes = bytes, .overlap_bytes = bytes, .retained_bytes = unused}};
        }
    }

    // A view owns its pending work. Reuse an in-flight superset across views,
    // transforms and material edits. Only the render thread consumes the future.
    auto const matches = [&](RayBuildQueue::AtlasTicket const& candidate) {
        auto const& input = candidate.input;
        if (!range_updates && input.repack != reason)
            return false;
        // A patch targets one exact immutable predecessor and mesh set. A
        // removed mesh can invalidate its capacity and fragmentation policy.
        if (input.repack == RayAtlasReason::None && (reason != RayAtlasReason::None || input.previous != previous->atlas)) {
            return false;
        }
        if (input.repack == RayAtlasReason::None || paged) {
            std::unordered_set<RayBlas const*> requested;
            for (auto const& row : placements) {
                if (needed(row)) {
                    requested.insert(row.blas.get());
                }
            }
            if (requested.size() != input.included.size()) {
                return false;
            }
        }
        return candidate.result.valid() && input.traversal == settings.traversal && input.separate == separate &&
               input.partitioned == partitioned && input.morton == morton &&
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
        RayAtlasInput input{.traversal = settings.traversal, .separate = separate, .partitioned = partitioned, .morton = morton};
        input.repack = reason;
        if (reason == RayAtlasReason::None)
            input.previous = previous->atlas;
        if (range_updates && compressed && previous && previous->kind == kind && previous->traversal == settings.traversal &&
            gpu_requested && previous->compressed) {
            input.previous = previous->atlas;
            input.previous_compressed = previous->compressed->partitions;
        }
        for (auto const& row : placements) {
            if (needed(row)) {
                input.include(row.blas);
            }
        }
        if (!defer && reason == RayAtlasReason::None && compatible && rigid)
            retain_rigid_detail(input, *previous->atlas, settings.build, paged);
        // Unpaged CPU atlases can serve overlapping views. A page cache
        // pins coarse meshes independently of the current ray representation.
        if (!deformed && !gpu_requested && !paged) {
            for (auto const& entry : meshes_) {
                if (auto const mesh = entry.second.lock();
                    mesh && !mesh->detail_page && (kind == RayAtlasKind::Unified || !mesh->source->deformation_active)) {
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
    bool const refit = range_updates && packed.changed.empty() && gpu && previous && previous->morton == morton && previous->gpu_built &&
                       previous->kind == kind && previous->traversal == settings.traversal &&
                       (compressed ? previous->compressed && previous->compressed->partitions == packed.compressed
                                   : gpu_bvh_can_refit(*previous->atlas, *atlas));
    std::vector<graphics::StaticBufferEdit> positions_edits, attributes_edits;
    if (!packed.changed.empty()) {
        if (!gpu || !compatible)
            throw std::logic_error("A ray range update lost its predecessor.");
        auto patch_stream = [&](auto& upload, auto& edits, ID3D12Resource* predecessor, std::size_t stride) {
            for (auto slot : packed.changed) {
                auto const offset = atlas->first_triangle(slot) * stride;
                auto const length = atlas->meshes()[slot]->triangles().size() * stride;
                if (!edits.empty() && edits.back().offset + edits.back().size == offset)
                    edits.back().size += length;
                else
                    edits.push_back({offset, length});
            }
            upload.predecessor = predecessor;
            upload.edits = edits;
        };
        patch_stream(uploads[0], positions_edits, previous->triangles.Get(), separate ? ray_vertex_stride : sizeof(RayGeometryTriangle));
        if (!attributes.empty())
            patch_stream(uploads[2], attributes_edits, previous->attributes.Get(), ray_attribute_stride);
    }
    if (gpu && !attributes.empty()) {
        uploads[1] = uploads[2];
    }
    auto buffers = graphics::upload_static_buffers(device_, std::span(uploads).first(1U + unsigned(!attributes.empty()) + unsigned(!gpu)));
    // Carry a strong reference into the new generation so publication and
    // fence retirement of the old one cannot invalidate a shared stream.
    auto const shared_bytes = separate && attributes.empty() && !packed.changed.empty() ? previous->attributes->GetDesc().Width : 0ULL;
    if (shared_bytes)
        buffers.push_back(previous->attributes);
    GpuBvhResult built;
    if (gpu) {
        auto& builder = gpu_bvh_builders_[shaders];
        if (!builder) {
            builder = std::make_shared<GpuBvhBuilder>(device_, shaders);
        }
        if (compressed) {
            std::optional<CompressedPatch> patch;
            if (!packed.changed.empty())
                patch = CompressedPatch{previous->nodes.Get(), packed.changed};
            built = builder->build_compressed(*atlas, *buffers.front().Get(), separate, packed.compressed,
                                              refit || patch ? previous->compressed : nullptr, false, patch);
        } else {
            built =
                builder->build(*atlas, *buffers.front().Get(), separate, refit || !packed.changed.empty() ? previous->nodes.Get() : nullptr,
                               partitioned ? &packed.partitions : nullptr,
                               morton ? std::span<unsigned const>(packed.changed) : std::span<unsigned const>{});
        }
    } else {
        built.node_count = static_cast<unsigned>(nodes.size());
        built.work.node_upload_bytes = nodes.size_bytes();
        built.nodes = std::move(buffers[1]);
        if (!alternate.roots.empty()) {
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
                          .morton = morton,
                          .gpu_refitted = refit || (!packed.changed.empty() && atlas->meshes()[packed.changed.front()]->refit_count() != 0),
                          .updated_slots = packed.changed,
                          .gpu_unavailable = gpu_requested && !gpu,
                          .rigid = rigid,
                          .cpu_layouts = std::move(cpu_layouts),
                          .compressed = std::move(built.compressed),
                          .work = built.work,
                          .gpu_roots = std::move(built.roots),
                          .atlas = std::move(atlas),
                          .triangles = std::move(buffers[0]),
                          .nodes = std::move(built.nodes),
                          .attributes = separate ? std::move(buffers.back()) : Microsoft::WRL::ComPtr<ID3D12Resource>{}});
    ray_geometry_.push_back(resident);
    RayAtlasUpdateStats update;
    update.action = !packed.changed.empty() ? RayAtlasAction::Range : RayAtlasAction::Repack;
    update.reason = packed.reason;
    update.jobs = built.work.jobs;
    update.upload_bytes = triangles.size_bytes() + attributes.size() + built.work.topology_bytes + built.work.node_upload_bytes;
    update.capacity_bytes = capacity(*resident);
    update.overlap_bytes = update.capacity_bytes + (previous ? capacity(*previous) : 0U) - shared_bytes;
    update.retained_bytes = slack(*resident->atlas);
    if (!packed.changed.empty())
        update.gpu_copy_bytes = update.capacity_bytes - triangles.size_bytes() - attributes.size() - shared_bytes;
    return {.buffers = std::move(resident), .uploaded = true, .background = background, .update = update};
}

std::shared_ptr<RenderVisibilityGeometry const>
RenderResources::visibility_geometry(ID3D12GraphicsCommandList&                                      list,
                                     std::span<std::shared_ptr<assets::MeshAsset const> const> const meshes,
                                     std::shared_ptr<RenderVisibilityGeometry const> previous, bool streaming, VisibilityUpload* upload) {
    if (upload)
        *upload = {};
    if (meshes.empty()) {
        return {};
    }
    for (auto candidate = visibility_geometry_.rbegin(); candidate != visibility_geometry_.rend(); ++candidate) {
        if (auto resident = candidate->lock(); resident && resident->valid->load() && std::ranges::all_of(meshes, [&](auto const& mesh) {
                                                   return resident->atlas->contains(*mesh);
                                               })) {
            return resident;
        }
    }
    if (!streaming || previous.use_count() != 1 || !previous->valid->load())
        previous.reset();
    PackedVisibilityGeometry::BroadcastSet uniform;
    for (auto const& source : meshes)
        if (auto mesh = find_mesh(*source); mesh && mesh->vertex_view.StrideInBytes == vertex_prefix)
            uniform.insert(source.get());
    auto       atlas = std::make_shared<PackedVisibilityGeometry const>(meshes, previous ? previous->atlas.get() : nullptr,
                                                                        previous ? previous->buffer->GetDesc().Width : 0U, uniform);
    auto const reuse = atlas->reuses_buffer();
    Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
    if (reuse) {
        buffer = previous->buffer;
    } else {
        previous.reset();
        auto const spare = std::min<std::size_t>(atlas->size() / 8, 16U * 1024U * 1024U);
        if (streaming && spare && spare <= UINT32_MAX - atlas->size()) {
            auto desc = graphics::buffer_description(atlas->size() + spare, D3D12_RESOURCE_FLAG_NONE);
            buffer = graphics::create_optional_resource(device_, desc, D3D12_RESOURCE_STATE_COMMON, L"Streaming visibility geometry",
                                                        graphics::MemorySubsystem::Visibility);
        }
        if (!buffer)
            buffer = graphics::create_buffer(device_.native(), atlas->size(), D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON,
                                             L"Shared visibility geometry", graphics::MemorySubsystem::Visibility);
    }
    // Raster geometry is already resident. Keep the packed shader layout
    // without staging the entire scene again when a single detail page changes.
    auto staging = device_.upload(atlas->headers());
    struct Copy {
        ID3D12Resource* resource;
        UINT64          offset, size, destination;
    };
    std::vector<Copy>                                          copies;
    std::unordered_map<ID3D12Resource*, D3D12_RESOURCE_STATES> states;
    UINT64                                                     cursor = 0;
    std::size_t                                                copied = 0, changed = 0;
    auto const append = [&](ID3D12Resource* source, UINT64 address, UINT64 bytes, D3D12_RESOURCE_STATES state) {
        states[source] |= state;
        copies.push_back({source, address - source->GetGPUVirtualAddress(), bytes, cursor});
        cursor += bytes;
        copied += bytes;
    };
    for (auto const& source : atlas->sources()) {
        if (reuse && previous->atlas->contains(*source) && previous->atlas->broadcast(*source) == atlas->broadcast(*source) &&
            previous->atlas->payload_offset(*source) == atlas->payload_offset(*source))
            continue;
        ++changed;
        cursor = atlas->payload_offset(*source);
        auto const mesh = find_mesh(*source);
        if (!mesh)
            throw std::logic_error("Visibility requires published geometry.");
        append(mesh->vertices.Get(), mesh->vertex_view.BufferLocation + static_cast<UINT64>(mesh->base_vertex) * sizeof(assets::MeshVertex),
               source->vertices.size() * mesh->vertex_view.StrideInBytes + (atlas->broadcast(*source) ? vertex_tail : 0U),
               D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        append(mesh->indices.Get(), mesh->index_view.BufferLocation + static_cast<UINT64>(mesh->first_index) * sizeof(unsigned),
               source->indices.size() * sizeof(unsigned), D3D12_RESOURCE_STATE_INDEX_BUFFER | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        if (source->deformation_active && source->previous_pose_valid) {
            append(mesh->previous_vertices.Get(), mesh->previous_vertex_view.BufferLocation,
                   source->previous_positions.size() * sizeof(DirectX::XMFLOAT3),
                   D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        }
    }
    // A detail page binds both streams from one buffer. Pooled meshes share
    // individual streams. Transition and retain each allocation exactly once.
    std::vector<ID3D12Resource*> resources{buffer.Get(), staging.Get()};
    for (auto const& [resource, state] : states)
        resources.push_back(resource);
    device_.retain_upload_targets(resources);
    for (auto const& [resource, state] : states)
        graphics::Device::transition(list, *resource, state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    if (reuse)
        graphics::Device::transition(list, *buffer.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    list.CopyBufferRegion(buffer.Get(), 0U, staging.Get(), 0U, atlas->headers().size());
    for (auto const& copy : copies)
        list.CopyBufferRegion(buffer.Get(), copy.destination, copy.resource, copy.offset, copy.size);
    for (auto const& [resource, state] : states)
        graphics::Device::transition(list, *resource, D3D12_RESOURCE_STATE_COPY_SOURCE, state);
    graphics::Device::transition(list, *buffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    auto resident = std::make_shared<RenderVisibilityGeometry const>(RenderVisibilityGeometry{
        .copied_payload_bytes = copied, .copied_meshes = changed, .atlas = std::move(atlas), .buffer = std::move(buffer)});
    device_.observe_recording([valid = resident->valid](auto const& submission) {
        if (!submission.complete() || submission.error != graphics::SubmissionError::None)
            valid->store(false);
    });
    if (upload)
        *upload = {changed, copied, resident->atlas->headers().size(), reuse};
    visibility_geometry_.push_back(resident);
    return resident;
}

std::shared_ptr<assets::MeshAsset const> RenderResources::page_source(std::shared_ptr<assets::MeshAsset const> const& input) {
    auto& alias = page_aliases_[input.get()];
    if (alias.input.lock() == input) {
        if (auto live = alias.canonical.lock())
            return live;
    }
    auto const& a = *input;
    alias = {input, input};
    if (a.deformation_active || a.previous_pose_valid || a.morph_pose || !a.previous_positions.empty() || !a.skin_vertices.empty() ||
        !a.skin_influences.empty() || !a.morph_targets.empty() || a.recompute_deformed_normals || a.vertices.empty() || a.indices.empty())
        return input;

    // Sample bounded windows to narrow candidates without hashing an entire
    // new asset. Only exact stream and metadata equality grants an alias.
    auto sample = [](auto const& stream) {
        auto       bytes = std::as_bytes(std::span(stream));
        auto const size = std::min<std::size_t>(bytes.size(), 64);
        auto const hash = [&](std::size_t offset) {
            return std::hash<std::string_view>{}({reinterpret_cast<char const*>(bytes.data() + offset), size});
        };
        return bytes.size() ^ hash(0) ^ (hash((bytes.size() - size) / 2) << 1) ^ (hash(bytes.size() - size) << 2);
    };
    auto const key = sample(a.vertices) ^ (sample(a.indices) << 1);
    auto const [first, end] = page_sources_.equal_range(key);
    for (auto it = first; it != end; ++it) {
        auto other = it->second.lock();
        if (!other)
            continue;
        auto const& b = *other;
        if (a.vertices.size() != b.vertices.size() || a.indices.size() != b.indices.size() || a.shading != b.shading ||
            a.topology != b.topology || a.texcoord_mask != b.texcoord_mask || a.tangent_texcoord != b.tangent_texcoord ||
            a.source_mesh_name != b.source_mesh_name || a.source_primitive_index != b.source_primitive_index ||
            a.source_name_unique != b.source_name_unique || std::memcmp(&a.min, &b.min, sizeof(a.min)) ||
            std::memcmp(&a.max, &b.max, sizeof(a.max)) ||
            std::memcmp(a.vertices.data(), b.vertices.data(), a.vertices.size() * sizeof(assets::MeshVertex)) ||
            std::memcmp(a.indices.data(), b.indices.data(), a.indices.size() * sizeof(std::uint32_t)))
            continue;
        alias.canonical = other;
        return other;
    }
    page_sources_.emplace(key, input);
    return input;
}

void RenderResources::prune() {
    auto const expired = [](auto const& item) { return item.second.expired(); };
    std::erase_if(page_aliases_, [](auto const& entry) { return entry.second.input.expired() || entry.second.canonical.expired(); });
    std::erase_if(page_sources_, expired);
    std::erase_if(page_directories_, expired);
    std::erase_if(morph_streams_, expired);
    std::erase_if(meshes_, expired);
    std::erase_if(rigid_sources_, [](auto const& item) {
        return item.second.source.expired() || std::ranges::all_of(item.second.builds, [](auto const& weak) { return weak.expired(); });
    });
    std::erase_if(textures_, expired);
    std::erase_if(streams_, expired);
    std::erase_if(environments_, expired);
    std::erase_if(visibility_geometry_, [](auto const& geometry) { return geometry.expired(); });
    std::erase_if(pending_atlases_, [](auto const& ticket) { return ticket.expired(); });
    std::erase_if(ray_geometry_, [](auto const& geometry) { return geometry.expired(); });
}
} // namespace tajs::renderer
