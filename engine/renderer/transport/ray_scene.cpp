#include "engine/renderer/transport/ray_scene.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/descriptors/descriptor_heap.h"
#include "engine/renderer/frame/frame_layout.h"
#include "engine/renderer/geometry/render_resources.h"
#include "engine/renderer/materials/material_textures.h"

#include <algorithm>
#include <stdexcept>
#include <unordered_map>

namespace tajs::renderer {
namespace {
using namespace frame_layout;

constexpr std::size_t material_offset = offsetof(InstanceData, color_opacity);
constexpr unsigned    material_stride{sizeof(InstanceData) - material_offset};
static_assert(material_stride == 72U + sizeof(GpuMaterialLayers));
constexpr unsigned slots[] = {ray_nodes_srv, ray_instances_srv, ray_materials_srv};
constexpr unsigned strides[] = {graphics::d3d_uint<sizeof(RayBvhNode)>(), graphics::d3d_uint<sizeof(RayGpuInstance)>(), material_stride};
constexpr wchar_t const* names[] = {L"Ray TLAS", L"Ray mesh instances", L"Ray instance materials"};
constexpr unsigned       indexed_header_bias = 3U;
constexpr unsigned       ray_stream_descriptor_base = material_texture_srv + MaterialTextures::slot_count + geometry_descriptor_count;

void bind_ray_raw(ID3D12Device& device, ID3D12Resource* resource, D3D12_CPU_DESCRIPTOR_HANDLE descriptor) {
    D3D12_SHADER_RESOURCE_VIEW_DESC const view{
        .Format = DXGI_FORMAT_R32_TYPELESS,
        .ViewDimension = D3D12_SRV_DIMENSION_BUFFER,
        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
        .Buffer = {.FirstElement = 0U,
                   .NumElements = resource ? static_cast<unsigned>(resource->GetDesc().Width / 4U) : 1U,
                   .StructureByteStride = 0U,
                   .Flags = D3D12_BUFFER_SRV_FLAG_RAW}};
    device.CreateShaderResourceView(resource, &view, descriptor);
}
} // namespace

RayScene::RayScene(RenderResources& resources, graphics::DescriptorHeap const& srvs, std::filesystem::path const& shaders)
    : render_resources_(resources), graphics_(resources.device()), srvs_(srvs), shaders_(shaders) {
    for (unsigned index = 0U; index < resources_.size(); ++index) {
        structured_view(graphics_.native(), nullptr, 1U, strides[index], srvs_.cpu(slots[index]));
    }
    bind_geometry();
}

bool RayScene::gpu_binary_active() const { return ready_ && ((geometry_ && geometry_->gpu_built) || (poses_ && poses_->gpu_built)); }

std::string_view ray_mesh_fallback_name(RayMeshFallback reason) {
    switch (reason) {
        case RayMeshFallback::None:
            return "none";
        case RayMeshFallback::SingleLeaf:
            return "single_leaf";
        case RayMeshFallback::CompressionSize:
            return "compression_size";
        case RayMeshFallback::CompressionRange:
            return "compression_range";
        case RayMeshFallback::CompressionEncoding:
            return "compression_encoding";
        case RayMeshFallback::GpuAddressRange:
            return "gpu_address_range";
    }
    return "unknown";
}

std::vector<RayMeshLayout> RayScene::mesh_layouts(std::span<SceneInstance const> sections) const {
    std::vector<RayMeshLayout> result;
    if (!prepared_acceleration() || sections.size() != acceleration_->instances().size())
        return result;
    for (auto const* bound : {geometry_.get(), poses_.get()}) {
        if (!bound)
            continue;
        bool const                                pose = bound == poses_.get();
        std::unordered_map<unsigned, std::size_t> rows;
        for (auto const& mesh : bound->atlas->meshes()) {
            auto const root = bound->atlas->root(*mesh);
            auto const index = rows.size();
            rows.emplace(root, result.size());
            auto& row = result.emplace_back();
            row.cpu_root = root;
            row.gpu_root = bound->gpu_roots.empty() ? root : bound->gpu_roots.at(root);
            row.triangles = static_cast<unsigned>(mesh->triangle_count());
            row.pose_atlas = pose;
            row.gpu_built = bound->gpu_built;
            if (bound->compressed) {
                using Mode = CompressedPartitions::Mode;
                auto const& layout = bound->compressed->partitions->meshes[index];
                row.gpu_built = layout.gpu();
                switch (layout.mode) {
                    case Mode::Group:
                        row.traversal = bound->traversal;
                        break;
                    case Mode::SingleLeaf:
                        row.fallback = RayMeshFallback::SingleLeaf;
                        break;
                    case Mode::BinarySize:
                        row.fallback = RayMeshFallback::CompressionSize;
                        break;
                    case Mode::BinaryRange:
                        row.fallback = RayMeshFallback::CompressionRange;
                        break;
                }
            } else {
                if (!bound->cpu_layouts.empty())
                    row.traversal = bound->cpu_layouts[index];
                if (bound->gpu_unavailable)
                    row.fallback = RayMeshFallback::GpuAddressRange;
                else if (row.traversal == scene::RayTraversalMethod::Binary && mesh->nodes().size() == 1U &&
                         bound->traversal != scene::RayTraversalMethod::Binary)
                    row.fallback = RayMeshFallback::SingleLeaf;
                else if (row.traversal != bound->traversal)
                    row.fallback = RayMeshFallback::CompressionEncoding;
            }
            row.gpu_refitted = row.gpu_built && bound->gpu_refitted &&
                               (bound->updated_slots.empty() || std::ranges::binary_search(bound->updated_slots, index));
        }
        for (unsigned i = 0; i < sections.size(); ++i) {
            auto const& instance = acceleration_->instances()[i];
            if (!acceleration_->has_blas(i) || (instance.deformed != 0U) != pose)
                continue;
            auto& row = result[rows.at(instance.blas_root)];
            row.owners.push_back({sections[i].id, sections[i].primitive, sections[i].mesh_page});
            if (row.placements++ == 0U) {
                row.entity = sections[i].id;
                row.primitive = sections[i].primitive;
            }
        }
    }
    return result;
}

std::optional<RayScene::Publication> RayScene::prepare(std::span<RayInstanceInput const> const    placements,
                                                       std::span<InstanceData const> const        instances,
                                                       std::vector<graphics::StaticBufferUpload>& uploads, SceneUploadStats& stats,
                                                       bool split, scene::RayBuildSettings settings, bool defer) {
    if (acceleration_.use_count() != 1)
        throw std::logic_error("A ray scene publication is already pending.");
    auto geometry = render_resources_.ray_geometry(placements, pending_atlas_,
                                                   {.kind = split ? RayAtlasKind::Static : RayAtlasKind::Unified,
                                                    .settings = settings,
                                                    .shaders = shaders_,
                                                    .previous = geometry_.get(),
                                                    .defer = defer,
                                                    .allow_indexed = true});
    stats.ray_atlas_pending = geometry.pending;
    stats.ray_atlas_update = geometry.update;
    if (geometry.pending) {
        return std::nullopt;
    }
    stats.ray_atlas_background = geometry.background;
    Publication publication;
    publication.materials.reserve(instances.size() * material_stride);
    for (auto const& instance : instances) {
        auto const bytes = std::as_bytes(std::span(&instance, 1U)).subspan(material_offset);
        static_cast<void>(publication.materials.insert(publication.materials.end(), bytes.begin(), bytes.end()));
    }

    bool const restore = !published_once_;
    publication.transaction = std::make_unique<RayAcceleration::Transaction>(acceleration_);
    publication.geometry = std::move(geometry.buffers);
    if (split) {
        auto poses = render_resources_.ray_geometry(
            placements, pending_atlas_,
            {.kind = RayAtlasKind::Deformed, .settings = settings, .shaders = shaders_, .previous = poses_.get()});
        stats.ray_deformed_atlas_uploaded = poses.uploaded;
        stats.ray_pose_atlas_update = poses.update;
        publication.poses = std::move(poses.buffers);
    }
    auto const update = acceleration_->set_instances(placements, publication.geometry ? publication.geometry->atlas : nullptr,
                                                     publication.poses ? publication.poses->atlas : nullptr, settings.instance_build,
                                                     settings.instance_rebuild_ratio(), publication.transaction.get());
    stats.ray_deformed_triangles = acceleration_->triangles(true).size();
    for (auto const* bound : {publication.geometry.get(), publication.poses.get()}) {
        if (bound) {
            auto const count = static_cast<unsigned>(bound->atlas->meshes().size());
            stats.ray_atlas_meshes += count;
            unsigned gpu_meshes = bound->gpu_built ? count : 0U;
            if (bound->compressed) {
                gpu_meshes = 0U;
                for (auto const& mesh : bound->compressed->partitions->meshes)
                    gpu_meshes += mesh.gpu();
            }
            stats.ray_gpu_meshes += gpu_meshes;
            if (settings.gpu_binary)
                stats.ray_gpu_fallback_meshes += count - gpu_meshes;
            bool const uploaded = bound == publication.geometry.get() ? geometry.uploaded : stats.ray_deformed_atlas_uploaded;
            if (uploaded) {
                if (bound->gpu_refitted)
                    stats.ray_gpu_refit_meshes +=
                        bound->updated_slots.empty() ? gpu_meshes : static_cast<unsigned>(bound->updated_slots.size());
                stats.ray_gpu_dispatches += bound->work.dispatches;
                stats.ray_gpu_scratch_bytes += bound->work.scratch_bytes;
                stats.ray_gpu_topology_bytes += bound->work.topology_bytes;
                stats.ray_node_upload_bytes += bound->work.node_upload_bytes;
            }
            stats.ray_atlas_single_leaves += bound->single_leaves;
            stats.ray_atlas_binary_fallbacks += bound->binary_fallbacks;
            stats.ray_atlas_node_bytes += bound->node_count * sizeof(RayBvhNode);
            stats.ray_atlas_triangle_bytes += bound->indexed ? bound->triangles->GetDesc().Width : bound->atlas->triangle_bytes();
            stats.ray_atlas_triangle_directory_bytes += bound->atlas->triangle_directory_bytes();
            for (auto const& mesh : bound->atlas->meshes())
                stats.ray_blas_triangle_order_bytes += mesh->triangle_order_bytes();
        }
    }
    stats.ray_static_atlas_uploaded = geometry.uploaded;
    stats.ray_blas_uploaded = geometry.uploaded || stats.ray_deformed_atlas_uploaded;
    stats.ray_tlas_rebuilt = update.tlas_rebuilt;
    stats.ray_tlas_refitted = update.tlas_refitted;
    stats.ray_tlas_quality_rebuilt = update.quality_rebuilt;
    // Alternate layouts can move GPU roots even when packed CPU roots stay fixed.
    bool const remap = publication.geometry != geometry_ || publication.poses != poses_;
    bool const cleared = update.instances_changed && acceleration_->tlas_nodes().empty();
    bool const changed[] = {update.tlas_rebuilt || update.tlas_refitted || cleared || restore, update.instances_changed || restore || remap,
                            publication.materials != material_bytes_ || restore};
    auto       gpu_instances = acceleration_->instances();
    if (changed[1] && ((publication.geometry &&
                        (publication.geometry->indexed || publication.geometry->attributes || !publication.geometry->gpu_roots.empty())) ||
                       (publication.poses && !publication.poses->gpu_roots.empty()))) {
        // Keep the CPU acceleration in its original binary order. Only the
        // upload copy needs the compact atlas's absolute GPU offsets.
        publication.remapped_instances.assign(gpu_instances.begin(), gpu_instances.end());
        for (std::size_t row = 0; row < placements.size(); ++row) {
            if (!placements[row].blas) {
                continue;
            }
            auto& record = publication.remapped_instances[row];
            // ray-query.slang uses 0 for interleaved triangles, 1 for the
            // pose atlas and 2 for split attributes on the primary atlas.
            if (!placements[row].deformed && publication.geometry->attributes) {
                record.deformed = 2U;
            }
            auto const& bound = *(placements[row].deformed ? publication.poses : publication.geometry);
            if (bound.indexed) {
                auto const slot = bound.atlas->mesh_slot(*placements[row].blas);
                record.deformed = indexed_header_bias + bound.indexed->first_header +
                                  graphics::d3d_uint<IndexedRayStreams::words_per_header * sizeof(std::uint32_t)>() * slot;
            }
            auto const& roots = bound.gpu_roots;
            if (!roots.empty()) {
                record.blas_root = roots.at(record.blas_root);
            }
        }
        gpu_instances = publication.remapped_instances;
    }
    std::span<std::byte const> const bytes[] = {std::as_bytes(acceleration_->tlas_nodes()), std::as_bytes(gpu_instances),
                                                publication.materials};
    for (unsigned index = 0U; index < resources_.size(); ++index) {
        if (changed[index]) {
            publication.counts[index] = static_cast<unsigned>(bytes[index].size() / strides[index]);
            if (!bytes[index].empty()) {
                uploads.push_back({.bytes = bytes[index],
                                   .final_state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                   .name = names[index],
                                   .subsystem = graphics::MemorySubsystem::RayTracing});
            }
        }
    }
    return publication;
}

void RayScene::retiring_resources(Publication const& publication, std::vector<ID3D12Resource*>& resources) const {
    if (geometry_ && geometry_ != publication.geometry) {
        resources.push_back(geometry_->triangles.Get());
        if (geometry_->attributes) {
            resources.push_back(geometry_->attributes.Get());
        }
        resources.push_back(geometry_->nodes.Get());
        if (geometry_->indexed) {
            for (auto const& stream : geometry_->indexed->resources)
                resources.push_back(stream.Get());
        }
    }
    if (poses_ && poses_ != publication.poses) {
        resources.push_back(poses_->triangles.Get());
        resources.push_back(poses_->attributes.Get());
        resources.push_back(poses_->nodes.Get());
    }
    for (unsigned index = 0U; index < resources_.size(); ++index) {
        if (publication.counts[index].has_value() && resources_[index] != nullptr) {
            resources.push_back(resources_[index].Get());
        }
    }
}

void RayScene::publish(Publication publication, std::span<Microsoft::WRL::ComPtr<ID3D12Resource>> buffers) {
    if (!publication.transaction || !publication.transaction->owns(acceleration_.get()))
        throw std::logic_error("Mismatched ray scene publication.");
    auto const required = std::ranges::count_if(publication.counts, [](auto count) { return count && *count != 0U; });
    if (buffers.size() < static_cast<std::size_t>(required))
        throw std::invalid_argument("Incomplete ray scene upload.");
    if (geometry_ != publication.geometry || poses_ != publication.poses) {
        geometry_ = std::move(publication.geometry);
        poses_ = std::move(publication.poses);
        bind_geometry();
    }
    unsigned buffer = 0U;
    for (unsigned index = 0U; index < resources_.size(); ++index) {
        if (auto const count = publication.counts[index]) {
            if (*count != 0U) {
                resources_[index] = std::move(buffers[buffer++]);
            } else {
                static_cast<void>(resources_[index].Reset());
            }
            structured_view(graphics_.native(), resources_[index].Get(), std::max(*count, 1U), strides[index], srvs_.cpu(slots[index]));
        }
    }
    material_bytes_ = std::move(publication.materials);
    publication.transaction->commit();
    published_once_ = true;
    ready_ = true;
}

void RayScene::bind_geometry() {
    auto const* indexed = geometry_ && geometry_->indexed ? &*geometry_->indexed : nullptr;
    bool const  separate = geometry_ && geometry_->attributes;
    auto const  primary_count = geometry_ ? static_cast<unsigned>(geometry_->atlas->triangle_count()) : 1U;
    structured_view(graphics_.native(), geometry_ && !separate && !indexed ? geometry_->triangles.Get() : nullptr,
                    separate || indexed ? 1U : primary_count, graphics::d3d_uint<sizeof(RayGeometryTriangle)>(),
                    srvs_.cpu(ray_triangles_srv));
    structured_view(graphics_.native(), separate ? geometry_->triangles.Get() : nullptr, separate ? primary_count : 1U,
                    graphics::d3d_uint<ray_vertex_stride>(), srvs_.cpu(split_vertices_srv));
    structured_view(graphics_.native(), separate ? geometry_->attributes.Get() : nullptr, separate ? primary_count : 1U,
                    graphics::d3d_uint<ray_attribute_stride>(), srvs_.cpu(split_attributes_srv));
    structured_view(graphics_.native(), geometry_ ? geometry_->nodes.Get() : nullptr, geometry_ ? geometry_->node_count : 1U,
                    graphics::d3d_uint<sizeof(RayBvhNode)>(), srvs_.cpu(ray_blas_srv));
    auto const triangles = poses_ ? static_cast<unsigned>(poses_->atlas->triangle_count()) : 1U;
    structured_view(graphics_.native(), poses_ ? poses_->triangles.Get() : nullptr, triangles, graphics::d3d_uint<ray_vertex_stride>(),
                    srvs_.cpu(deformed_vertices_srv));
    structured_view(graphics_.native(), poses_ ? poses_->attributes.Get() : nullptr, triangles, graphics::d3d_uint<ray_attribute_stride>(),
                    srvs_.cpu(deformed_attributes_srv));
    structured_view(graphics_.native(), poses_ ? poses_->nodes.Get() : nullptr, poses_ ? poses_->node_count : 1U,
                    graphics::d3d_uint<sizeof(RayBvhNode)>(), srvs_.cpu(deformed_nodes_srv));
    bind_ray_raw(graphics_.native(), indexed ? geometry_->triangles.Get() : nullptr, srvs_.cpu(indexed_ray_geometry_srv));
    if (indexed) {
        for (unsigned stream = 0; stream < indexed->resources.size(); ++stream) {
            bind_ray_raw(graphics_.native(), indexed->resources[stream].Get(), srvs_.cpu(ray_stream_descriptor_base + stream));
        }
    }
}
} // namespace tajs::renderer
