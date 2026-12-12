#include "engine/renderer/transport/ray_scene.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/descriptors/descriptor_heap.h"
#include "engine/renderer/frame/frame_layout.h"
#include "engine/renderer/geometry/render_resources.h"

namespace tajs::renderer {
namespace {
using namespace frame_layout;

constexpr std::size_t material_offset = offsetof(InstanceData, color_opacity);
constexpr unsigned    material_stride{sizeof(InstanceData) - material_offset};
static_assert(material_stride == 72U + sizeof(GpuMaterialLayers));
constexpr unsigned slots[] = {ray_nodes_srv, ray_instances_srv, ray_materials_srv};
constexpr unsigned strides[] = {graphics::d3d_uint<sizeof(RayBvhNode)>(), graphics::d3d_uint<sizeof(RayGpuInstance)>(), material_stride};
constexpr wchar_t const* names[] = {L"Ray TLAS", L"Ray mesh instances", L"Ray instance materials"};
} // namespace

RayScene::RayScene(RenderResources& resources, graphics::DescriptorHeap const& srvs)
    : render_resources_(resources), graphics_(resources.device()), srvs_(srvs) {
    for (unsigned index = 0U; index < resources_.size(); ++index) {
        structured_view(graphics_.native(), nullptr, 1U, strides[index], srvs_.cpu(slots[index]));
    }
    bind_geometry();
}

RayScene::Publication RayScene::prepare(std::span<RayInstanceInput const> const placements, std::span<InstanceData const> const instances,
                                        std::vector<graphics::StaticBufferUpload>& uploads, SceneUploadStats& stats, bool split,
                                        scene::RayBuildSettings settings) {
    Publication publication;
    publication.materials.reserve(instances.size() * material_stride);
    for (auto const& instance : instances) {
        auto const bytes = std::as_bytes(std::span(&instance, 1U)).subspan(material_offset);
        static_cast<void>(publication.materials.insert(publication.materials.end(), bytes.begin(), bytes.end()));
    }

    bool const restore = rebuild_buffers_;
    rebuild_buffers_ = true;
    auto geometry = render_resources_.ray_geometry(placements, split ? RayAtlasKind::Static : RayAtlasKind::Unified, settings);
    publication.geometry = std::move(geometry.buffers);
    if (split) {
        auto poses = render_resources_.ray_geometry(placements, RayAtlasKind::Deformed, settings);
        stats.ray_deformed_atlas_uploaded = poses.uploaded;
        publication.poses = std::move(poses.buffers);
    }
    auto const update = acceleration_.set_instances(placements, publication.geometry ? publication.geometry->atlas : nullptr,
                                                    publication.poses ? publication.poses->atlas : nullptr);
    stats.ray_deformed_triangles = acceleration_.triangles(true).size();
    stats.ray_static_atlas_uploaded = geometry.uploaded;
    stats.ray_blas_uploaded = geometry.uploaded || stats.ray_deformed_atlas_uploaded;
    stats.ray_tlas_rebuilt = update.tlas_rebuilt;
    stats.ray_tlas_refitted = update.tlas_refitted;
    bool const changed[] = {update.tlas_rebuilt || update.tlas_refitted || restore, update.instances_changed || restore,
                            publication.materials != material_bytes_ || restore};
    std::span<std::byte const> const bytes[] = {std::as_bytes(acceleration_.tlas_nodes()), std::as_bytes(acceleration_.instances()),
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
        resources.push_back(geometry_->nodes.Get());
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
    rebuild_buffers_ = false;
    ready_ = true;
}

void RayScene::bind_geometry() {
    structured_view(graphics_.native(), geometry_ ? geometry_->triangles.Get() : nullptr,
                    geometry_ ? static_cast<unsigned>(geometry_->atlas->triangles().size()) : 1U,
                    graphics::d3d_uint<sizeof(RayGeometryTriangle)>(), srvs_.cpu(ray_triangles_srv));
    structured_view(graphics_.native(), geometry_ ? geometry_->nodes.Get() : nullptr,
                    geometry_ ? static_cast<unsigned>(geometry_->atlas->nodes().size()) : 1U, graphics::d3d_uint<sizeof(RayBvhNode)>(),
                    srvs_.cpu(ray_blas_srv));
    auto const triangles = poses_ ? static_cast<unsigned>(poses_->atlas->triangles().size()) : 1U;
    structured_view(graphics_.native(), poses_ ? poses_->triangles.Get() : nullptr, triangles, graphics::d3d_uint<ray_vertex_stride>(),
                    srvs_.cpu(deformed_vertices_srv));
    structured_view(graphics_.native(), poses_ ? poses_->attributes.Get() : nullptr, triangles, graphics::d3d_uint<ray_attribute_stride>(),
                    srvs_.cpu(deformed_attributes_srv));
    structured_view(graphics_.native(), poses_ ? poses_->nodes.Get() : nullptr,
                    poses_ ? static_cast<unsigned>(poses_->atlas->nodes().size()) : 1U, graphics::d3d_uint<sizeof(RayBvhNode)>(),
                    srvs_.cpu(deformed_nodes_srv));
}
} // namespace tajs::renderer
