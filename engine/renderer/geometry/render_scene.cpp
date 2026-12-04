#include "engine/renderer/geometry/render_scene.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/memory/static_upload.h"
#include "engine/renderer/frame/frame_layout.h"
#include "engine/renderer/geometry/indexed_mesh.h"
#include "engine/renderer/shadows/shadow_system.h"

#include <cmath>
#include <cstring>
#include <stdexcept>

namespace tajs::renderer {
namespace {
using namespace DirectX;
using namespace frame_layout;
using graphics::Device;
using Microsoft::WRL::ComPtr;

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
    static_assert(sizeof(InstanceData) == 160); // All fields have 4-byte alignment and leave no padding.
    return std::memcmp(&left, &right, sizeof(InstanceData)) == 0;
}

InstanceData gpu_instance(const SceneInstance &instance, const MaterialTextures::Publication &textures) {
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
    data.origin_orientation = {instance.transform._41, instance.transform._42, instance.transform._43,
                               determinant < 0 ? -1.0f : 1.0f};
    data.color_opacity = {m.base_color.x, m.base_color.y, m.base_color.z, m.opacity};
    data.material_factors = {m.roughness, m.metallic, m.normal_scale, m.occlusion_strength};
    data.emission_cutoff = {m.emission.x, m.emission.y, m.emission.z, m.alpha_cutoff};
    data.textures = {textures.binding(m.base_color_texture, TextureColorSpace::Srgb),
                     textures.binding(m.metallic_roughness_texture, TextureColorSpace::Linear),
                     textures.binding(m.normal_texture, TextureColorSpace::Linear),
                     textures.binding(m.occlusion_texture, TextureColorSpace::Linear),
                     textures.binding(m.emissive_texture, TextureColorSpace::Srgb)};
    data.double_sided = instance.mesh ? static_cast<std::uint32_t>(m.double_sided) : 2;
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
}

void RenderScene::cull(ID3D12GraphicsCommandList &list, const XMFLOAT4X4 &view_projection) {
    culling_.record(list, view_projection, *instance_buffer_.Get());
}

RenderScene::ResidentMesh RenderScene::upload_mesh(std::span<const Vertex> vertices,
                                                std::span<const std::uint32_t> indices) {
    const auto vertex_bytes = std::as_bytes(vertices);
    const auto index_bytes = std::as_bytes(indices);
    if (vertex_bytes.size() > UINT_MAX || index_bytes.size() > UINT_MAX) {
        throw std::length_error("A mesh exceeds the D3D12 vertex or index view limit.");
    }
    const graphics::StaticBufferUpload uploads[] = {
        {vertex_bytes, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER, L"Mesh vertices"},
        {index_bytes, D3D12_RESOURCE_STATE_INDEX_BUFFER, L"Mesh indices"}
    };
    auto buffers = graphics::upload_static_buffers(graphics_, uploads);
    ResidentMesh mesh;
    mesh.vertices = std::move(buffers[0]);
    mesh.indices = std::move(buffers[1]);
    mesh.vertex_view = {mesh.vertices->GetGPUVirtualAddress(), static_cast<UINT>(vertex_bytes.size()), sizeof(Vertex)};
    mesh.index_view = {mesh.indices->GetGPUVirtualAddress(), static_cast<UINT>(index_bytes.size()), DXGI_FORMAT_R32_UINT};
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
    // Scene descriptors and uploads are shared by all queued frames.
    graphics_.wait_idle();
    auto scene = build_scene(document);
    auto lights = build_lights(document);
    scene::validate_environment(document.environment);
    auto pending_environment = document.environment;
    const bool environment_changed = environment_ != pending_environment;
    const bool environment_source_changed = environment_.source != document.environment.source;
    graphics::SampledTexture next_environment;
    if (environment_source_changed && !document.environment.source.empty()) {
        const auto image = platform::read_radiance_hdr(document.environment.source);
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
            new_meshes.emplace(&source, upload_mesh(source.vertices, source.indices));
            ++stats.mesh_uploads;
        }
    }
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
    new_data.reserve(scene.instances.size());
    for (const auto &instance : scene.instances) {
        new_data.push_back(gpu_instance(instance, textures));
    }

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
    if (new_data.size() > UINT_MAX / sizeof(InstanceData)) {
        throw std::length_error("The scene exceeds the D3D12 instance view limit.");
    }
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
    ComPtr<ID3D12Resource> dirty_upload;
    if (!updates.empty()) {
        dirty_upload = graphics_.upload(instance_bytes);
    }
    if (geometry_changed) {
        culling_.publish(culling_bounds, batches);
    }
    if (instance_count_changed) {
        instance_buffer_ = instance_bytes.empty() ? ComPtr<ID3D12Resource>{} : std::move(buffers.front());
    } else if (dirty_upload) {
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
        graphics_.submit();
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
    if (!ray_queries && (geometry_changed || stats.instance_bytes != 0)) {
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
    instances_ = std::move(scene.instances);
    instance_data_ = std::move(new_data);
    if (ray_publication) {
        rays_.publish(std::move(*ray_publication), std::span(buffers).subspan(ray_buffer_start));
    }

    shadows.publish(world_bounds_, scene.direction_to_light, document.camera.near_distance_m, casters_changed,
                    local_views_changed || (lights_changed && local_storage_changed));
    return {stats, radiance_changed};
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
