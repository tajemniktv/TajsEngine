#include "engine/renderer/geometry/render_scene.h"
#include "engine/core/log.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/memory/static_upload.h"
#include "engine/graphics/resources/resource.h"
#include "engine/renderer/frame/frame_layout.h"
#include "engine/renderer/geometry/indexed_mesh.h"
#include "engine/renderer/shadows/shadow_system.h"
#include "engine/scene/components.h"

#include <bit>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace tajs::renderer {
namespace {
using namespace DirectX;
using namespace frame_layout;
using graphics::Device;
using Microsoft::WRL::ComPtr;

std::array<graphics::StaticBufferUpload, 2> mesh_uploads(std::span<const Vertex> vertices,
                                                        std::span<const std::uint32_t> indices) {
    const auto vertex_bytes = std::as_bytes(vertices);
    const auto index_bytes = std::as_bytes(indices);
    if (vertex_bytes.size() > UINT_MAX || index_bytes.size() > UINT_MAX) {
        throw std::length_error("A mesh exceeds the D3D12 vertex or index view limit.");
    }
    return {{
        {vertex_bytes, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER, L"Mesh vertices"},
        {index_bytes, D3D12_RESOURCE_STATE_INDEX_BUFFER, L"Mesh indices"}
    }};
}

bool same_mesh(const SceneInstance &left, const SceneInstance &right) {
    return left.shape == right.shape && left.mesh == right.mesh;
}

bool same_geometry(const SceneInstance &left, const SceneInstance &right) {
    return same_mesh(left, right) && std::memcmp(&left.transform, &right.transform, sizeof(left.transform)) == 0;
}

bool same_shadow_caster(const SceneInstance &left, const SceneInstance &right) {
    const auto &a = left.material;
    const auto &b = right.material;
    return same_geometry(left, right) && a.double_sided == b.double_sided && a.alpha_cutoff == b.alpha_cutoff &&
           (a.alpha_cutoff == 0 || (a.opacity == b.opacity && a.base_color_texture == b.base_color_texture));
}

bool same_instance_data(const InstanceData &left, const InstanceData &right) {
    static_assert(sizeof(InstanceData) == 160 + sizeof(GpuMaterialLayers));
    return std::memcmp(&left, &right, sizeof(InstanceData)) == 0;
}

bool same_surface(const SceneInstance &left, const SceneInstance &right) {
    return left.id == right.id && left.primitive == right.primitive && same_mesh(left, right);
}

bool same_gpu_material(const InstanceData &left, const InstanceData &right) {
    constexpr auto start = offsetof(InstanceData, color_opacity);
    return std::memcmp(reinterpret_cast<const std::byte *>(&left) + start,
                       reinterpret_cast<const std::byte *>(&right) + start, sizeof(InstanceData) - start) == 0;
}

struct GpuSurfaceInstance {
    XMFLOAT4X4 previous_transform;
    std::array<std::uint32_t, 2> entity_id;
    std::uint32_t has_previous;
    std::uint32_t padding = 0;
};
static_assert(sizeof(GpuSurfaceInstance) == 80);
static_assert(offsetof(InstanceData, color_opacity) == 88);

InstanceData gpu_instance(const SceneInstance &instance, const MaterialTextures::Publication &textures, unsigned row) {
    using graphics::TextureColorSpace;
    InstanceData data{};
    const auto transform = XMLoadFloat4x4(&instance.transform);
    const auto determinant = XMVectorGetX(XMMatrixDeterminant(transform));
    if (!std::isfinite(determinant) || std::abs(determinant) < 1e-20f) {
        throw std::invalid_argument("A mesh instance has a singular transform.");
    }
    const auto inverse_transpose = XMMatrixTranspose(XMMatrixInverse(nullptr, transform));
    for (unsigned i = 0; i < 3; ++i) {
        XMStoreFloat3(&data.axes[i], transform.r[i]);
        XMStoreFloat3(&data.normal_axes[i], inverse_transpose.r[i]);
    }
    const auto &m = instance.material;
    data.origin = {instance.transform._41, instance.transform._42, instance.transform._43};
    data.source_row_orientation = row | (determinant < 0 ? 0x8000'0000u : 0u);
    data.color_opacity = {m.base_color.x, m.base_color.y, m.base_color.z, m.opacity};
    data.material_factors = {m.roughness, m.metallic, m.normal_scale, m.occlusion_strength};
    data.emission_cutoff = {m.emission.x, m.emission.y, m.emission.z, m.alpha_cutoff};
    data.textures = {textures.binding(m.base_color_texture, TextureColorSpace::Srgb),
                     textures.binding(m.metallic_roughness_texture, TextureColorSpace::Linear),
                     textures.binding(m.normal_texture, TextureColorSpace::Linear),
                     textures.binding(m.occlusion_texture, TextureColorSpace::Linear),
                     textures.binding(m.emissive_texture, TextureColorSpace::Srgb)};
    data.double_sided = instance.mesh ? static_cast<std::uint32_t>(m.double_sided) : 2;
    const auto dielectric = m.specular_color;
    const auto sheen = m.sheen_color;
    const auto attenuation = m.attenuation_color;
    const auto diffuse = m.diffuse_transmission_color;
    data.layers = {
        {dielectric.x, dielectric.y, dielectric.z, m.index_of_refraction},
        {m.specular_factor, m.coat, m.coat_roughness, m.coat_normal_scale},
        {sheen.x, sheen.y, sheen.z, m.sheen_roughness},
        {m.transmission, m.thickness_m, m.attenuation_distance_m, m.dispersion},
        {attenuation.x, attenuation.y, attenuation.z, m.diffuse_transmission},
        {diffuse.x, diffuse.y, diffuse.z, m.unlit ? 1.0f : 0.0f},
        {textures.binding(m.specular_texture, TextureColorSpace::Linear),
         textures.binding(m.specular_color_texture, TextureColorSpace::Srgb),
         textures.binding(m.coat_texture, TextureColorSpace::Linear),
         textures.binding(m.coat_roughness_texture, TextureColorSpace::Linear),
         textures.binding(m.coat_normal_texture, TextureColorSpace::Linear),
         textures.binding(m.sheen_color_texture, TextureColorSpace::Srgb),
         textures.binding(m.sheen_roughness_texture, TextureColorSpace::Linear),
         textures.binding(m.transmission_texture, TextureColorSpace::Linear),
         textures.binding(m.thickness_texture, TextureColorSpace::Linear),
         textures.binding(m.diffuse_transmission_texture, TextureColorSpace::Linear),
         textures.binding(m.diffuse_transmission_color_texture, TextureColorSpace::Srgb),
         std::bit_cast<std::uint32_t>(m.thickness_m > 0 ? std::cbrt(std::abs(determinant)) : 1.0f)},
    };
    return data;
}

} // namespace

RenderScene::RenderScene(Device &graphics, const std::filesystem::path &assets, const graphics::DescriptorHeap &srvs,
                         unsigned material_capacity)
    : graphics_(graphics), srvs_(srvs), material_textures_(graphics, srvs, material_texture_srv, material_capacity),
      culling_(graphics, assets, sizeof(InstanceData)), rays_(graphics, srvs) {
    auto &device = graphics.native();
    D3D12_SHADER_RESOURCE_VIEW_DESC null_environment{
        .Format = scene_color_format,
        .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING
    };
    null_environment.Texture2D.MipLevels = 1;
    device.CreateShaderResourceView(nullptr, &null_environment, srvs_.cpu(environment_srv));
    structured_view(device, nullptr, 1, sizeof(AnalyticLight), srvs_.cpu(lights_srv));
    structured_view(device, nullptr, 1, sizeof(XMFLOAT4X4), srvs_.cpu(local_matrices_srv));
    make_primitive_meshes();
    core::log_format(core::LogLevel::Info, "renderer", "Render scene ready with {} material texture slots", material_capacity);
}

void RenderScene::cull(ID3D12GraphicsCommandList &list, const XMFLOAT4X4 &view_projection) {
    culling_.record(list, view_projection, *instance_buffer_.Get());
}

RenderScene::ResidentMesh RenderScene::upload_mesh(std::span<const Vertex> vertices,
                                                std::span<const std::uint32_t> indices) {
    auto buffers = graphics::upload_static_buffers(graphics_, mesh_uploads(vertices, indices));
    return resident_mesh(std::move(buffers[0]), std::move(buffers[1]));
}

RenderScene::ResidentMesh RenderScene::resident_mesh(ComPtr<ID3D12Resource> vertices, ComPtr<ID3D12Resource> indices) {
    ResidentMesh mesh;
    mesh.vertices = std::move(vertices);
    mesh.indices = std::move(indices);
    mesh.vertex_view = {mesh.vertices->GetGPUVirtualAddress(), static_cast<UINT>(mesh.vertices->GetDesc().Width), sizeof(Vertex)};
    mesh.index_view = {mesh.indices->GetGPUVirtualAddress(), static_cast<UINT>(mesh.indices->GetDesc().Width), DXGI_FORMAT_R32_UINT};
    return mesh;
}

void RenderScene::make_primitive_meshes() {
    for (const auto shape : {scene::Shape::Box, scene::Shape::Column}) {
        auto corners = primitive_vertices(shape);
        const auto indexed = index_mesh(corners);
        auto mesh = upload_mesh(indexed.vertices, indexed.indices);
        mesh.corners = std::move(corners);
        meshes_[static_cast<unsigned>(shape)] = std::move(mesh);
    }
}

ScenePublication RenderScene::publish(const scene::SceneDocument &document, bool ray_queries, ShadowSystem &shadows) {
    const scene::SceneTransforms transforms(document);
    const auto camera_near = scene::evaluate_scene_camera(document, transforms).near_distance_m;
    auto scene = build_scene(document, transforms);
    auto lights = build_lights(document, transforms);
    auto pending_environment = scene::scene_environment(document);
    scene::validate_environment(pending_environment);
    const bool environment_changed = environment_ != pending_environment;
    const bool environment_source_changed = environment_.source != pending_environment.source ||
                                            environment_.texture != pending_environment.texture ||
                                            environment_.encoded != pending_environment.encoded;
    graphics::SampledTexture next_environment;
    if (pending_environment.texture && !pending_environment.encoded) {
        throw std::invalid_argument("Resolve the native environment texture before publishing the scene.");
    }
    if (environment_source_changed && (!pending_environment.source.empty() || pending_environment.encoded)) {
        const auto image = pending_environment.encoded ? platform::decode_radiance_hdr(*pending_environment.encoded) :
                           platform::read_radiance_hdr(pending_environment.source);
        next_environment = graphics::upload_hdr_texture(graphics_, image, L"Scene HDR environment");
    }
    auto local_shadow_views = plan_local_shadow_matrices(lights, shadows.layer_budget());
    auto &local_shadows = shadows.local_maps();
    const auto light_bytes = std::as_bytes(std::span(lights));
    const auto current_light_bytes = std::as_bytes(std::span(lights_));
    const bool lights_changed = !std::ranges::equal(light_bytes, current_light_bytes);
    SceneUploadStats stats;
    std::array<bool, 2> primitive_used{};
    decltype(imported_meshes_) new_meshes;
    std::vector<const assets::MeshAsset *> new_mesh_sources;
    std::vector<graphics::StaticBufferUpload> mesh_requests;
    for (const auto &instance : scene.instances) {
        if (!instance.mesh) {
            primitive_used[static_cast<unsigned>(instance.shape)] = true;
        } else if (!new_meshes.contains(instance.mesh.get())) {
            const auto existing = imported_meshes_.find(instance.mesh.get());
            if (existing != imported_meshes_.end()) {
                new_meshes.emplace(existing->first, existing->second);
                continue;
            }
            const auto &source = *instance.mesh;
            new_meshes.try_emplace(&source);
            new_mesh_sources.push_back(&source);
            const auto requests = mesh_uploads(source.vertices, source.indices);
            mesh_requests.insert(mesh_requests.end(), requests.begin(), requests.end());
        }
    }
    auto mesh_buffers = graphics::upload_static_buffers(graphics_, mesh_requests);
    for (std::size_t index = 0; index < new_mesh_sources.size(); ++index) {
        new_meshes.at(new_mesh_sources[index]) = resident_mesh(std::move(mesh_buffers[2 * index]),
                                                              std::move(mesh_buffers[2 * index + 1]));
    }
    stats.mesh_uploads = static_cast<unsigned>(new_mesh_sources.size());
    stats.meshes_in_use = static_cast<unsigned>(std::ranges::count(primitive_used, true) + new_meshes.size());
    const bool geometry_changed = !std::ranges::equal(instances_, scene.instances, same_geometry);
    const bool casters_changed = !std::ranges::equal(instances_, scene.instances, same_shadow_caster);
    std::vector<CullingBounds> culling_bounds;
    std::vector<CullingBatch> batches;
    if (geometry_changed) {
        culling_bounds.reserve(scene.instances.size());
        for (const auto &instance : scene.instances) {
            culling_bounds.push_back({instance.bounds.min, instance.bounds.max});
        }
        for (std::size_t first = 0; first < scene.instances.size();) {
            std::size_t end = first + 1;
            const auto &instance = scene.instances[first];
            while (end < scene.instances.size() && same_mesh(instance, scene.instances[end])) {
                ++end;
            }
            const auto &mesh = instance.mesh ? new_meshes.at(instance.mesh.get())
                                             : meshes_[static_cast<unsigned>(instance.shape)];
            const auto index_count = static_cast<UINT>(mesh.index_view.SizeInBytes / sizeof(std::uint32_t));
            batches.push_back({static_cast<unsigned>(first), static_cast<unsigned>(end - first), index_count});
            first = end;
        }
    }
    auto textures = material_textures_.prepare(scene.instances);
    stats.texture_uploads = textures.uploads;
    std::vector<InstanceData> new_data;
    if (scene.instances.size() > UINT_MAX / sizeof(InstanceData)) {
        throw std::length_error("The scene exceeds the D3D12 instance view limit.");
    }
    new_data.reserve(scene.instances.size());
    for (unsigned i = 0; i < scene.instances.size(); ++i) {
        new_data.push_back(gpu_instance(scene.instances[i], textures, i));
    }
    const bool surfaces_changed = !std::ranges::equal(instances_, scene.instances, same_surface);
    const bool materials_changed = !std::ranges::equal(instance_data_, new_data, same_gpu_material) || stats.texture_uploads != 0;
    const bool temporal_changed = surfaces_changed || materials_changed || lights_changed || environment_changed;

    const bool instance_count_changed = instances_.size() != scene.instances.size();
    std::vector<RayInstanceInput> placements;
    if (ray_queries) {
        placements.reserve(scene.instances.size());
        for (std::size_t i = 0; i < scene.instances.size(); ++i) {
            const auto &instance = scene.instances[i];
            auto &mesh = instance.mesh ? new_meshes.at(instance.mesh.get()) : meshes_[static_cast<unsigned>(instance.shape)];
            if (!mesh.blas) {
                if (instance.mesh) {
                    mesh.blas = build_ray_blas(instance.mesh->vertices, instance.mesh->indices);
                } else {
                    const auto indexed = index_mesh(mesh.corners);
                    mesh.blas = build_ray_blas(indexed.vertices, indexed.indices);
                }
            }
            placements.push_back({mesh.blas, instance.transform, instance.id});
        }
    }

    struct InstanceUpdate {
        std::size_t first;
        std::size_t count;
    };
    std::vector<InstanceUpdate> updates;
    std::vector<InstanceData> dirty_data;
    if (!instance_count_changed) {
        for (std::size_t first = 0; first < instance_data_.size();) {
            if (same_instance_data(instance_data_[first], new_data[first])) {
                ++first;
                continue;
            }
            std::size_t end = first;
            do {
                dirty_data.push_back(new_data[end++]);
            } while (end < instance_data_.size() && !same_instance_data(instance_data_[end], new_data[end]));
            updates.push_back({first, end - first});
            first = end;
        }
    }
    const auto instance_bytes = instance_count_changed ? std::as_bytes(std::span(new_data))
                                                       : std::as_bytes(std::span(dirty_data));
    std::vector<graphics::StaticBufferUpload> uploads;
    if (instance_count_changed && !instance_bytes.empty()) {
        uploads.push_back({instance_bytes, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER, L"Scene instances"});
    }
    const auto light_buffer_index = uploads.size();
    const auto local_shadow_bytes = std::as_bytes(std::span(local_shadow_views));
    const bool local_views_changed = !std::ranges::equal(local_shadow_bytes, std::as_bytes(local_shadows.matrices()));
    if (lights_changed) {
        uploads.push_back({light_bytes, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, L"Scene lights"});
        if (!local_shadow_bytes.empty()) {
            uploads.push_back({local_shadow_bytes, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, L"Local shadow matrices"});
        }
    }
    const auto ray_buffer_start = uploads.size();
    std::optional<RayScene::Publication> ray_publication;
    if (ray_queries) {
        ray_publication = rays_.prepare(placements, new_data, uploads, stats);
    }
    auto buffers = graphics::upload_static_buffers(graphics_, uploads);
    std::optional<LocalShadowMaps> pending_atlas;
    const bool local_storage_changed = std::max(1U, static_cast<unsigned>(local_shadow_views.size())) != local_shadows.layers();
    if (local_storage_changed) {
        pending_atlas.emplace(graphics_, std::move(local_shadow_views));
    }
    std::optional<FrustumCulling::Publication> culling_publication;
    if (geometry_changed) {
        culling_publication = culling_.prepare(culling_bounds, batches);
    }
    std::optional<decltype(previous_surfaces_)> still_present;
    if (surfaces_changed && !previous_surfaces_.empty()) {
        // A removal or mesh replacement between draws breaks correspondence even if the old ID returns.
        still_present.emplace();
        for (const auto &instance : scene.instances) {
            const SurfaceKey key{instance.id, instance.primitive};
            const auto found = previous_surfaces_.find(key);
            if (found != previous_surfaces_.end() && found->second.shape == instance.shape &&
                found->second.mesh == instance.mesh) {
                still_present->emplace(key, found->second);
            }
        }
    }
    std::vector<ID3D12Resource *> retiring;
    if (instance_count_changed && instance_buffer_) {
        retiring.push_back(instance_buffer_.Get());
    }
    if (environment_source_changed && environment_texture_.resource) {
        retiring.push_back(environment_texture_.resource.Get());
    }
    for (const auto &[source, mesh] : imported_meshes_) {
        if (!new_meshes.contains(source)) {
            retiring.push_back(mesh.vertices.Get());
            retiring.push_back(mesh.indices.Get());
        }
    }
    if (lights_changed) {
        retiring.push_back(light_buffer_.Get());
        retiring.push_back(local_shadow_matrices_.Get());
        if (pending_atlas) {
            retiring.push_back(&local_shadows.resource());
        }
    }
    if (culling_publication) {
        const auto resources = culling_.retired_resources(*culling_publication);
        retiring.insert(retiring.end(), resources.begin(), resources.end());
    }
    material_textures_.retiring_resources(textures, retiring);
    if (ray_publication) {
        rays_.retiring_resources(*ray_publication, retiring);
    }
    graphics_.defer_release(retiring);

    if (!updates.empty()) {
        auto dirty_upload = graphics_.stage_upload(instance_bytes.size());
        const D3D12_RANGE no_read{0, 0};
        void *mapped = nullptr;
        graphics::check(dirty_upload->Map(0, &no_read, &mapped), "Map instance upload arena");
        std::memcpy(mapped, instance_bytes.data(), instance_bytes.size());
        const D3D12_RANGE written{0, instance_bytes.size()};
        dirty_upload->Unmap(0, &written);
        ID3D12Resource *references[] = {dirty_upload.Get(), instance_buffer_.Get()};
        graphics_.retain_upload_targets(references);
        auto &list = graphics_.begin();
        constexpr auto vertex_state = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
        constexpr auto copy_state = D3D12_RESOURCE_STATE_COPY_DEST;
        Device::transition(list, *instance_buffer_.Get(), vertex_state, copy_state);
        std::size_t source_offset = 0;
        for (const auto [first, count] : updates) {
            const auto length = count * sizeof(InstanceData);
            list.CopyBufferRegion(instance_buffer_.Get(), first * sizeof(InstanceData), dirty_upload.Get(), source_offset, length);
            source_offset += length;
        }
        Device::transition(list, *instance_buffer_.Get(), copy_state, vertex_state);
        graphics_.submit(false, false);
    }
    if (instance_count_changed) {
        instance_buffer_ = instance_bytes.empty() ? ComPtr<ID3D12Resource>{} : std::move(buffers.front());
    }
    if (culling_publication) {
        culling_.publish(std::move(*culling_publication));
    }
    stats.instance_bytes = instance_bytes.size();
    if (environment_source_changed) {
        environment_texture_ = std::move(next_environment);
        if (environment_texture_.resource) {
            environment_texture_.write_srv(graphics_.native(), srvs_.cpu(environment_srv));
        } else {
            D3D12_SHADER_RESOURCE_VIEW_DESC view{
                .Format = scene_color_format,
                .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
                .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING
            };
            view.Texture2D.MipLevels = 1;
            graphics_.native().CreateShaderResourceView(nullptr, &view, srvs_.cpu(environment_srv));
        }
    }
    environment_ = std::move(pending_environment);
    const bool radiance_changed = geometry_changed || stats.instance_bytes != 0 || stats.texture_uploads != 0 ||
                                  lights_changed || environment_changed;
    if (!ray_queries && (geometry_changed || surfaces_changed || stats.instance_bytes != 0)) {
        rays_.invalidate();
    }
    world_bounds_ = {scene.min, scene.max};

    if (geometry_changed) {
        batches_ = std::move(batches);
    }
    material_textures_.publish(std::move(textures));
    imported_meshes_ = std::move(new_meshes);
    if (lights_changed) {
        if (pending_atlas) {
            local_shadows.swap_storage(*pending_atlas);
        } else {
            local_shadows.publish(std::move(local_shadow_views));
        }
        light_buffer_ = std::move(buffers[light_buffer_index]);
        structured_view(graphics_.native(), light_buffer_.Get(), static_cast<unsigned>(lights.size()),
                        sizeof(AnalyticLight), srvs_.cpu(lights_srv));
        local_shadow_matrices_ = local_shadow_bytes.empty() ? ComPtr<ID3D12Resource>{}
                                                            : std::move(buffers[light_buffer_index + 1]);
        structured_view(graphics_.native(), local_shadow_matrices_.Get(),
                        std::max(1U, static_cast<unsigned>(local_shadows.matrices().size())),
                        sizeof(XMFLOAT4X4), srvs_.cpu(local_matrices_srv));
        local_shadows.write_srv(srvs_.cpu(local_depth_srv));
        lights_ = std::move(lights);
    }
    if (geometry_changed || surfaces_changed) {
        ++surface_revision_;
    }
    if (still_present) {
        previous_surfaces_.swap(*still_present);
    }
    instances_ = std::move(scene.instances);
    instance_data_ = std::move(new_data);
    if (ray_publication) {
        rays_.publish(std::move(*ray_publication), std::span(buffers).subspan(ray_buffer_start));
    }

    shadows.publish(world_bounds_, scene.direction_to_light, camera_near, casters_changed,
                    local_views_changed || (lights_changed && local_storage_changed));
    return {stats, radiance_changed, temporal_changed};
}

D3D12_GPU_VIRTUAL_ADDRESS RenderScene::surface_instances(unsigned frame_slot) {
    auto &slot = surface_slots_.at(frame_slot);
    if (slot.current_revision == surface_revision_ && slot.previous_revision == previous_surface_revision_) {
        return slot.buffer->GetGPUVirtualAddress();
    }

    // Bind a real buffer even for an empty scene; no vertex shader reads that placeholder record.
    const auto record_count = std::max<std::uint64_t>(1, instances_.size());
    const auto bytes = record_count * sizeof(GpuSurfaceInstance);
    if (bytes > slot.capacity) {
        const auto capacity = std::bit_ceil(record_count) * sizeof(GpuSurfaceInstance);
        slot.buffer = graphics::create_buffer(graphics_.native(), capacity, D3D12_HEAP_TYPE_UPLOAD,
                                               D3D12_RESOURCE_STATE_GENERIC_READ, L"View surface instances");
        slot.capacity = capacity;
    }

    const D3D12_RANGE no_read{0, 0};
    void *mapped = nullptr;
    graphics::check(slot.buffer->Map(0, &no_read, &mapped), "Map view surface instances");
    auto *records = static_cast<GpuSurfaceInstance *>(mapped);
    if (instances_.empty()) {
        records[0] = {};
    }
    for (std::size_t i = 0; i < instances_.size(); ++i) {
        const auto &instance = instances_[i];
        const auto previous = previous_surfaces_.find({instance.id, instance.primitive});
        const bool has_previous = previous != previous_surfaces_.end();
        records[i] = {has_previous ? previous->second.transform : instance.transform,
                      {static_cast<std::uint32_t>(instance.id), static_cast<std::uint32_t>(instance.id >> 32)},
                      has_previous ? 1u : 0u};
    }
    const D3D12_RANGE written{0, bytes};
    slot.buffer->Unmap(0, &written);
    slot.current_revision = surface_revision_;
    slot.previous_revision = previous_surface_revision_;
    return slot.buffer->GetGPUVirtualAddress();
}

void RenderScene::finish_surface_frame() {
    if (previous_surface_revision_ == surface_revision_) {
        return;
    }
    decltype(previous_surfaces_) next;
    next.reserve(instances_.size());
    for (const auto &instance : instances_) {
        if (instance.id != 0) {
            next.emplace(SurfaceKey{instance.id, instance.primitive}, PreviousSurface{instance.shape, instance.mesh, instance.transform});
        }
    }
    previous_surfaces_ = std::move(next);
    previous_surface_revision_ = surface_revision_;
}

void RenderScene::reset_surface_history() {
    previous_surfaces_.clear();
    previous_surface_revision_ = 0;
}

void RenderScene::draw(ID3D12GraphicsCommandList &list, bool use_culling) const {
    if (batches_.empty()) {
        return;
    }
    const D3D12_VERTEX_BUFFER_VIEW instance_view = use_culling ? culling_.vertex_view() : D3D12_VERTEX_BUFFER_VIEW{
        instance_buffer_->GetGPUVirtualAddress(), static_cast<UINT>(instances_.size() * sizeof(InstanceData)), sizeof(InstanceData)
    };
    list.IASetVertexBuffers(1, 1, &instance_view);
    for (unsigned index = 0; index < batches_.size(); ++index) {
        const auto &batch = batches_[index];
        const auto &instance = instances_[batch.first];
        const auto &mesh = instance.mesh ? imported_meshes_.at(instance.mesh.get())
                                         : meshes_[static_cast<unsigned>(instance.shape)];
        list.IASetVertexBuffers(0, 1, &mesh.vertex_view);
        list.IASetIndexBuffer(&mesh.index_view);
        if (use_culling) {
            culling_.draw(list, index);
        } else {
            list.DrawIndexedInstanced(batch.index_count, batch.count, 0, 0, batch.first);
        }
    }
}

} // namespace tajs::renderer
