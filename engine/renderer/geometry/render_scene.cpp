#include "engine/renderer/geometry/render_scene.h"
#include "engine/core/log.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/memory/static_upload.h"
#include "engine/graphics/resources/resource.h"
#include "engine/renderer/frame/frame_layout.h"
#include "engine/renderer/shadows/shadow_system.h"
#include "engine/renderer/emitters/light_tree.h"
#include "engine/renderer/visibility/visibility_geometry.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

namespace tajs::renderer {
namespace {
using namespace DirectX;
using namespace frame_layout;
using graphics::Device;
using Microsoft::WRL::ComPtr;

std::array<graphics::StaticBufferUpload, 2U> mesh_uploads(std::span<Vertex const> const        vertices,
                                                          std::span<std::uint32_t const> const indices) {
    auto const vertex_bytes = std::as_bytes(vertices);
    auto const index_bytes = std::as_bytes(indices);
    if (vertex_bytes.size() > std::numeric_limits<UINT>::max() || index_bytes.size() > std::numeric_limits<UINT>::max()) {
        throw std::length_error("A mesh exceeds the D3D12 vertex or index view limit.");
    }
    return {{{.bytes = vertex_bytes,
              .final_state = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER,
              .name = L"Mesh vertices",
              .subsystem = graphics::MemorySubsystem::Geometry},
             {.bytes = index_bytes,
              .final_state = D3D12_RESOURCE_STATE_INDEX_BUFFER,
              .name = L"Mesh indices",
              .subsystem = graphics::MemorySubsystem::Geometry}}};
}

bool same_mesh(SceneInstance const& left, SceneInstance const& right) { return left.mesh == right.mesh; }

bool continuous_pose(std::shared_ptr<assets::MeshAsset const> const& previous, std::shared_ptr<assets::MeshAsset const> const& current) {
    return previous == current ||
           (current->deformation_active && current->previous_pose_valid && current->previous_pose_source.lock() == previous);
}

bool fiber_surface(SceneInstance const& instance) {
    return instance.material.hair && instance.mesh->shading != assets::MeshShading::Unlit &&
           instance.mesh->topology == assets::MeshTopology::Triangles;
}

bool refractive(SceneInstance const& instance) {
    auto const& material = instance.material;
    bool const  constant_metal =
        !material.specular_glossiness && material.metallic == 1.0F && material.metallic_roughness_texture.image == nullptr;
    return !fiber_surface(instance) && instance.mesh->shading != assets::MeshShading::Unlit && !material.unlit && !constant_metal &&
           material.transmission > 0.0F && (material.interface_ior > 0.0F || material.index_of_refraction >= 1.0F);
}

bool view_layer(SceneInstance const& instance) { return instance.material.alpha_blend || refractive(instance); }

bool same_geometry(SceneInstance const& left, SceneInstance const& right) {
    static_assert(sizeof(XMFLOAT4X4) == 16U * sizeof(float));
    static_assert(sizeof(scene::Bounds) == 6U * sizeof(float));
    return same_mesh(left, right) &&
           std::ranges::equal(std::as_bytes(std::span(&left.transform, 1U)), std::as_bytes(std::span(&right.transform, 1U))) &&
           std::ranges::equal(std::as_bytes(std::span(&left.bounds, 1U)), std::as_bytes(std::span(&right.bounds, 1U)));
}

std::uint32_t sidedness(SceneInstance const& instance) {
    // Mode 2 uses the geometry's outward normals on both sides.
    return instance.authored_outward_normals ? 2U : (instance.material.double_sided ? 1U : 0U);
}

bool same_shadow_caster(SceneInstance const& left, SceneInstance const& right) {
    if (left.casts_shadows != right.casts_shadows) {
        return false;
    }
    if (!left.casts_shadows) {
        return true;
    }
    auto const& a = left.material;
    auto const& b = right.material;
    return same_geometry(left, right) && sidedness(left) == sidedness(right) && a.alpha_cutoff == b.alpha_cutoff &&
           a.alpha_blend == b.alpha_blend &&
           ((!a.alpha_blend && a.alpha_cutoff == 0.0F) || (a.opacity == b.opacity && a.base_color_texture == b.base_color_texture));
}

std::vector<CullingBatch> caster_batches(std::span<CullingBatch const> const batches, std::span<SceneInstance const> const sections) {
    std::vector<CullingBatch> result;
    result.reserve(batches.size());
    for (auto const& batch : batches) {
        auto const end = batch.first + batch.count;
        auto       cursor = batch.first;
        while (cursor < end) {
            while (cursor < end && !sections[cursor].casts_shadows) {
                ++cursor;
            }
            auto const first = cursor;
            while (cursor < end && sections[cursor].casts_shadows) {
                ++cursor;
            }
            if (cursor != first) {
                result.push_back({.first = first, .count = cursor - first, .index_count = batch.index_count});
            }
        }
    }
    return result;
}

bool same_instance_data(InstanceData const& left, InstanceData const& right) {
    static_assert(sizeof(InstanceData) == 160U + sizeof(GpuMaterialLayers));
    return std::ranges::equal(std::as_bytes(std::span(&left, 1U)), std::as_bytes(std::span(&right, 1U)));
}

bool same_surface(SceneInstance const& left, SceneInstance const& right) {
    return left.id == right.id && left.primitive == right.primitive && continuous_pose(left.mesh, right.mesh);
}

bool same_gpu_material(InstanceData const& left, InstanceData const& right) {
    constexpr auto start = offsetof(InstanceData, color_opacity);
    return std::ranges::equal(std::as_bytes(std::span(&left, 1U)).subspan(start), std::as_bytes(std::span(&right, 1U)).subspan(start));
}

struct GpuSurfaceInstance {
    XMFLOAT4X4                    previous_transform;
    std::array<std::uint32_t, 2U> entity_id;
    std::uint32_t                 has_previous;
    std::uint32_t                 geometry_offset = 0U;
};

static_assert(sizeof(GpuSurfaceInstance) == 80U);
static_assert(offsetof(GpuSurfaceInstance, geometry_offset) == 76U);
static_assert(offsetof(InstanceData, color_opacity) == 88U);

InstanceData gpu_instance(SceneInstance const& instance, MaterialTextures::Publication const& textures, unsigned row) {
    using assets::TextureColorSpace;
    InstanceData data{};
    auto const   transform = XMLoadFloat4x4(&instance.transform);
    auto const   determinant = XMVectorGetX(XMMatrixDeterminant(transform));
    if (!std::isfinite(determinant) || std::abs(determinant) < 1e-20F) {
        throw std::invalid_argument("A mesh instance has a singular transform.");
    }
    auto const inverse_transpose = XMMatrixTranspose(XMMatrixInverse(nullptr, transform));
    for (unsigned i = 0U; i < 3U; ++i) {
        XMStoreFloat3(&data.axes[i], transform.r[i]);
        XMStoreFloat3(&data.normal_axes[i], inverse_transpose.r[i]);
    }
    auto const& m = instance.material;
    bool const  hair = fiber_surface(instance);
    bool const  mesh_unlit = instance.mesh->shading == assets::MeshShading::Unlit;
    bool const  normal_maps = instance.mesh->shading == assets::MeshShading::Surface;
    data.origin = {instance.transform._41, instance.transform._42, instance.transform._43};
    data.source_row_orientation = row | (determinant < 0.0F ? 0x8000'0000U : 0U);
    data.color_opacity = {m.base_color.x, m.base_color.y, m.base_color.z, m.opacity};
    data.material_factors = {hair                    ? 1.0F
                             : m.specular_glossiness ? 1.0F - m.glossiness
                                                     : m.roughness,
                             hair || m.specular_glossiness ? 0.0F : m.metallic, m.normal_scale, m.occlusion_strength};
    data.emission_cutoff = {m.emission.x * m.emission_strength, m.emission.y * m.emission_strength, m.emission.z * m.emission_strength,
                            m.alpha_cutoff};
    data.textures = {textures.binding(m.base_color_texture, TextureColorSpace::SRgb),
                     textures.binding(m.metallic_roughness_texture, TextureColorSpace::Linear),
                     normal_maps ? textures.binding(m.normal_texture, TextureColorSpace::Linear) : 0U,
                     textures.binding(m.occlusion_texture, TextureColorSpace::Linear),
                     textures.binding(m.emissive_texture, TextureColorSpace::SRgb)};
    data.double_sided = instance.mesh->topology == assets::MeshTopology::Triangles ? sidedness(instance) : 2U;
    auto const dielectric = m.specular_color;
    auto const sheen = m.sheen_color;
    auto const attenuation = m.attenuation_color;
    auto const diffuse = m.diffuse_transmission_color;
    // Hair owns the full surface scattering event. Publish coverage and
    // emission normally and keep legacy optical boundary flags out of traversal.
    unsigned const coverage = m.alpha_blend ? 2U : 0U;
    unsigned const workflow = hair ? 128U
                                   : (m.unlit || mesh_unlit ? 1U : 0U) | (mesh_unlit && !m.unlit ? 4U : 0U) | (m.interface_thin ? 8U : 0U) |
                                         (m.null_interface ? 16U : 0U) | (m.medium_interface ? 32U : 0U) | (m.interface_ior > 0 ? 64U : 0U);
    data.layers = {
        .dielectric = {dielectric.x, dielectric.y, dielectric.z, m.index_of_refraction},
        .coat = {m.specular_factor, m.coat, m.coat_roughness, m.coat_normal_scale},
        .sheen = {sheen.x, sheen.y, sheen.z, m.sheen_roughness},
        .transmission = hair ? XMFLOAT4{} : XMFLOAT4{m.transmission, m.thickness_m, m.attenuation_distance_m, m.dispersion},
        .attenuation = {attenuation.x, attenuation.y, attenuation.z, hair ? 0.0F : m.diffuse_transmission},
        .diffuse_transmission = {diffuse.x, diffuse.y, diffuse.z, static_cast<float>(coverage | workflow)},
        .maps = {textures.binding(m.specular_texture, TextureColorSpace::Linear),
                 textures.binding(m.specular_color_texture, TextureColorSpace::SRgb),
                 textures.binding(m.coat_texture, TextureColorSpace::Linear),
                 textures.binding(m.coat_roughness_texture, TextureColorSpace::Linear),
                 normal_maps ? textures.binding(m.coat_normal_texture, TextureColorSpace::Linear) : 0U,
                 textures.binding(m.sheen_color_texture, TextureColorSpace::SRgb),
                 textures.binding(m.sheen_roughness_texture, TextureColorSpace::Linear),
                 textures.binding(m.transmission_texture, TextureColorSpace::Linear),
                 textures.binding(m.thickness_texture, TextureColorSpace::Linear),
                 textures.binding(m.diffuse_transmission_texture, TextureColorSpace::Linear),
                 textures.binding(m.diffuse_transmission_color_texture, TextureColorSpace::SRgb),
                 std::bit_cast<std::uint32_t>(m.thickness_m > 0.0F ? std::cbrt(std::abs(determinant)) : 1.0F)},
    };
    return data;
}

GpuAdvancedMaterial gpu_advanced_material(SceneInstance const& instance, MaterialTextures::Publication const& textures) {
    using assets::TextureColorSpace;
    auto const&         material = instance.material;
    GpuAdvancedMaterial result{
        .iridescence = {material.iridescence, material.iridescence_ior, material.iridescence_thickness_min_nm,
                        material.iridescence_thickness_max_nm},
        .anisotropy_glossiness = {material.anisotropy, material.anisotropy_rotation, material.glossiness,
                                  material.specular_glossiness && !fiber_surface(instance) ? 1.0F : 0.0F},
        .maps = {textures.binding(material.iridescence_texture, TextureColorSpace::Linear),
                 textures.binding(material.iridescence_thickness_texture, TextureColorSpace::Linear),
                 textures.binding(material.anisotropy_texture, TextureColorSpace::Linear),
                 textures.binding(material.specular_glossiness_texture, TextureColorSpace::SRgb)},
        .scatter_retroreflection = {material.scatter, material.scatter_anisotropy, material.retroreflection, material.bump_scale},
        .multiscatter_color = {material.multiscatter_color.x, material.multiscatter_color.y, material.multiscatter_color.z, 0},
        .scatter_maps = {textures.binding(material.scatter_texture, TextureColorSpace::Linear),
                         textures.binding(material.multiscatter_color_texture, TextureColorSpace::SRgb),
                         textures.binding(material.retroreflection_texture, TextureColorSpace::Linear),
                         instance.mesh->shading == assets::MeshShading::Surface &&
                                 instance.mesh->topology == assets::MeshTopology::Triangles
                             ? textures.binding(material.bump_texture, TextureColorSpace::Linear)
                             : 0U},
        .medium_inside_absorption = {material.medium_inside_absorption.x, material.medium_inside_absorption.y,
                                     material.medium_inside_absorption.z, material.medium_inside_anisotropy},
        .medium_inside_scattering = {material.medium_inside_scattering.x, material.medium_inside_scattering.y,
                                     material.medium_inside_scattering.z, material.interface_ior},
        .medium_outside_absorption = {material.medium_outside_absorption.x, material.medium_outside_absorption.y,
                                      material.medium_outside_absorption.z, material.medium_outside_anisotropy},
        .medium_outside_scattering = {material.medium_outside_scattering.x, material.medium_outside_scattering.y,
                                      material.medium_outside_scattering.z, 0},
        .hair_absorption_beta_m = {material.hair_absorption.x, material.hair_absorption.y, material.hair_absorption.z,
                                   material.hair_beta_m},
        .hair_beta_n_alpha = {material.hair_beta_n, material.hair_alpha_degrees, 0, 0}};
    if (auto const& layer = material.masked_layer) {
        result.masked_color_roughness = {layer->color.x, layer->color.y, layer->color.z, layer->roughness};
        result.masked_factors = {layer->metallic, layer->normal_scale, 0.F, 0.F};
        result.masked_maps = {
            textures.binding(layer->mask, TextureColorSpace::Linear), textures.binding(layer->color_map, TextureColorSpace::SRgb),
            textures.binding(layer->metallic_roughness_map, TextureColorSpace::Linear),
            instance.mesh->shading == assets::MeshShading::Surface && instance.mesh->topology == assets::MeshTopology::Triangles
                ? textures.binding(layer->normal_map, TextureColorSpace::Linear)
                : 0U};
    }
    if (auto const& layer = material.masked_layer2) {
        result.masked2_color_roughness = {layer->color.x, layer->color.y, layer->color.z, layer->roughness};
        result.masked2_factors = {layer->metallic, layer->normal_scale, 0.F, 0.F};
        result.masked2_maps = {
            textures.binding(layer->mask, TextureColorSpace::Linear), textures.binding(layer->color_map, TextureColorSpace::SRgb),
            textures.binding(layer->metallic_roughness_map, TextureColorSpace::Linear),
            instance.mesh->shading == assets::MeshShading::Surface && instance.mesh->topology == assets::MeshTopology::Triangles
                ? textures.binding(layer->normal_map, TextureColorSpace::Linear)
                : 0U};
    }
    result.paint_modifier_maps[0] = textures.binding(material.paint_modifiers, TextureColorSpace::Linear);
    return result;
}
} // namespace

RenderScene::RenderScene(RenderResources& resources, std::filesystem::path const& assets, graphics::DescriptorHeap const& srvs,
                         unsigned material_capacity)
    : resources_(resources), graphics_(resources.device()), srvs_(srvs),
      material_textures_(resources, srvs, material_texture_srv, material_capacity),
      culling_(graphics_, assets, graphics::d3d_uint<sizeof(InstanceData)>()), rays_(resources_, srvs) {
    auto&                                     device = graphics_.native();
    constexpr D3D12_SHADER_RESOURCE_VIEW_DESC null_environment{
        .Format = scene_color_format,
        .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
        .Texture2D = {.MostDetailedMip = 0U, .MipLevels = 1U, .PlaneSlice = 0U, .ResourceMinLODClamp = 0.0F}};
    device.CreateShaderResourceView(nullptr, &null_environment, srvs_.cpu(environment_srv));
    structured_view(device, nullptr, 1U, graphics::d3d_uint<sizeof(AnalyticLight)>(), srvs_.cpu(lights_srv));
    structured_view(device, nullptr, 1U, graphics::d3d_uint<sizeof(LightTreeNode)>(), srvs_.cpu(lighting_extension_srv));
    structured_view(device, nullptr, 1U, graphics::d3d_uint<sizeof(XMFLOAT4X4)>(), srvs_.cpu(local_matrices_srv));
    structured_view(device, nullptr, 1U, graphics::d3d_uint<sizeof(GpuAdvancedMaterial)>(), srvs_.cpu(advanced_materials_srv));
    core::log_format(core::LogLevel::Info, "renderer", "Render scene ready with {} material texture slots", material_capacity);
}

void RenderScene::prepare_visibility(ID3D12GraphicsCommandList& list) {
    if (std::ranges::none_of(instances_, [](auto const& instance) { return instance.mesh->topology == assets::MeshTopology::Triangles; }) ||
        (visibility_geometry_ && std::ranges::all_of(instances_, [&](auto const& instance) {
             return instance.mesh->topology != assets::MeshTopology::Triangles || visibility_geometry_->atlas->contains(*instance.mesh);
         }))) {
        return;
    }
    std::vector<std::shared_ptr<assets::MeshAsset const>> sources;
    sources.reserve(meshes_.size());
    for (auto const& [source, mesh] : meshes_) {
        if (source->topology == assets::MeshTopology::Triangles)
            sources.push_back(mesh->source);
    }
    auto next = resources_.visibility_geometry(list, sources);
    if (visibility_geometry_) {
        ID3D12Resource* resources[]{visibility_geometry_->buffer.Get()};
        graphics_.defer_release(resources);
    }
    D3D12_SHADER_RESOURCE_VIEW_DESC const view{.Format = DXGI_FORMAT_R32_TYPELESS,
                                               .ViewDimension = D3D12_SRV_DIMENSION_BUFFER,
                                               .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
                                               .Buffer = {.FirstElement = 0U,
                                                          .NumElements = static_cast<unsigned>(next->atlas->bytes().size() / 4U),
                                                          .StructureByteStride = 0U,
                                                          .Flags = D3D12_BUFFER_SRV_FLAG_RAW}};
    graphics_.native().CreateShaderResourceView(next->buffer.Get(), &view, srvs_.cpu(visibility_geometry_srv));
    visibility_geometry_ = std::move(next);
    ++surface_revision_;
}

void RenderScene::cull(ID3D12GraphicsCommandList& list, XMFLOAT4X4 const& view_projection, DepthPyramid const* depth, bool frustum) {
    if (instance_buffer_) {
        culling_.record(list, view_projection, *instance_buffer_.Get(), depth, frustum);
    }
}

ScenePublication RenderScene::publish(scene::RenderWorldSnapshot world, bool ray_queries, ShadowSystem& shadows) {
    resources_.prune();
    auto& sections = world.sections;
    if (sections.size() > std::numeric_limits<UINT>::max() / sizeof(InstanceData)) {
        throw std::length_error("The scene exceeds the D3D12 instance view limit.");
    }
    MaterialTextures::validate_bindings(sections);
    auto lights = build_lights(world);
    // The visibility buffer and shadow diagnostics describe the first visible
    // directional in Level order. Atmosphere selection never changes this order.
    auto const primary_directional = std::ranges::find(lights, 0U, &AnalyticLight::kind);
    if (primary_directional == lights.end()) {
        lights.insert(lights.begin(), AnalyticLight{.direction = {0, 1, 0}});
    } else {
        std::rotate(lights.begin(), primary_directional, primary_directional + 1);
    }
    auto const direction_to_light = lights.front().direction;
    auto       pending_environment = std::move(world.environment);
    scene::validate_environment(
        {.strength = pending_environment.strength, .yaw_degrees = pending_environment.yaw_degrees, .texture = pending_environment.texture});
    bool const                               environment_changed = environment_ != pending_environment;
    bool const                               environment_source_changed = environment_.texture != pending_environment.texture ||
                                                                          environment_.encoded != pending_environment.encoded ||
                                                                          environment_.image_based != pending_environment.image_based;
    std::shared_ptr<RenderEnvironment const> next_environment;
    if (pending_environment.texture && pending_environment.encoded == nullptr) {
        throw std::invalid_argument("Resolve the native environment texture before publishing the scene.");
    }
    if (environment_source_changed && pending_environment.encoded) {
        next_environment = resources_.environment(pending_environment.encoded, pending_environment.image_based);
    }
    lights.front().shadow_slice = no_local_shadow_slice; // The first directional has dedicated cascades.
    auto       local_shadow_views = plan_local_shadow_matrices(std::span(lights).subspan(1), shadows.layer_budget(), &world.bounds);
    auto&      local_shadows = shadows.local_maps();
    bool const local_views_changed =
        !std::ranges::equal(std::as_bytes(std::span(local_shadow_views)), std::as_bytes(local_shadows.matrices()));
    auto const        light_bytes = std::as_bytes(std::span(lights));
    auto const        current_light_bytes = std::as_bytes(std::span(lights_));
    bool const        lights_changed = local_views_changed || !std::ranges::equal(light_bytes, current_light_bytes);
    auto const        light_tree = lights_changed ? build_light_tree(lights) : std::vector<LightTreeNode>{};
    SceneUploadStats  stats;
    decltype(meshes_) new_meshes;
    std::vector<std::shared_ptr<assets::MeshAsset const>> new_mesh_sources;
    std::vector<std::size_t>                              mesh_buffer_offsets;
    std::vector<graphics::StaticBufferUpload>             mesh_requests;
    for (auto const& instance : sections) {
        auto const* source = instance.mesh.get();
        if (source == nullptr || source->vertices.empty() || source->indices.empty()) {
            throw std::invalid_argument("An evaluated mesh section requires indexed geometry.");
        }
        if (new_meshes.contains(source)) {
            continue;
        }
        if (auto shared = resources_.find_mesh(*source)) {
            static_cast<void>(new_meshes.emplace(source, std::move(shared)));
            continue;
        }
        auto const primitive_size = assets::vertices_per_primitive(source->topology);
        if (primitive_size == 0 || source->indices.size() % primitive_size != 0U ||
            std::ranges::any_of(source->indices, [&](auto index) { return index >= source->vertices.size(); })) {
            throw std::invalid_argument("An evaluated mesh section has invalid topology or primitive indices.");
        }
        static_cast<void>(new_meshes.try_emplace(source));
        new_mesh_sources.push_back(instance.mesh);
        mesh_buffer_offsets.push_back(mesh_requests.size());
        auto const requests = mesh_uploads(source->vertices, source->indices);
        static_cast<void>(mesh_requests.insert(mesh_requests.end(), requests.begin(), requests.end()));
        if (source->deformation_active && source->previous_pose_valid) {
            if (source->previous_positions.size() != source->vertices.size() ||
                !std::ranges::all_of(source->previous_positions, [](auto const& position) {
                    return std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z);
                })) {
                throw std::invalid_argument("An evaluated previous pose must contain one finite position per mesh vertex.");
            }
            mesh_requests.push_back({.bytes = std::as_bytes(std::span(source->previous_positions)),
                                     .final_state = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER,
                                     .name = L"Previous mesh positions"});
        }
    }
    auto mesh_buffers = graphics::upload_static_buffers(graphics_, mesh_requests);
    for (std::size_t index = 0U; index < new_mesh_sources.size(); ++index) {
        auto const& source = new_mesh_sources[index];
        auto const  offset = mesh_buffer_offsets[index];
        auto        previous =
            source->deformation_active && source->previous_pose_valid ? std::move(mesh_buffers[offset + 2U]) : ComPtr<ID3D12Resource>{};
        new_meshes.at(source.get()) =
            resources_.remember_mesh(source, std::move(mesh_buffers[offset]), std::move(mesh_buffers[offset + 1U]), std::move(previous));
    }
    bool const visibility_sources_changed =
        visibility_geometry_ && (new_meshes.size() != meshes_.size() ||
                                 std::ranges::any_of(meshes_, [&](auto const& item) { return !new_meshes.contains(item.first); }));
    stats.mesh_uploads = static_cast<unsigned>(new_mesh_sources.size());
    stats.meshes_in_use = static_cast<unsigned>(new_meshes.size());
    bool const geometry_changed = !std::ranges::equal(instances_, sections, same_geometry);
    bool const layer_flags_changed = !std::ranges::equal(instances_, sections, {}, view_layer, view_layer);
    bool const batches_changed = geometry_changed || layer_flags_changed;
    bool const casters_changed = !std::ranges::equal(instances_, sections, same_shadow_caster);
    bool const caster_flags_changed =
        !std::ranges::equal(instances_, sections, {}, &SceneInstance::casts_shadows, &SceneInstance::casts_shadows);
    std::vector<CullingBounds> culling_bounds;
    std::vector<CullingBatch>  batches;
    if (batches_changed) {
        culling_bounds.reserve(sections.size());
        for (auto const& instance : sections) {
            culling_bounds.push_back({.min = instance.bounds.min, .max = instance.bounds.max});
        }
        std::size_t first = 0U;
        while (first < sections.size()) {
            std::size_t end = first + 1U;
            auto const& instance = sections[first];
            while (end < sections.size() && same_mesh(instance, sections[end]) && view_layer(instance) == view_layer(sections[end])) {
                ++end;
            }
            auto const& mesh = new_meshes.at(instance.mesh.get());
            auto const  index_count = static_cast<UINT>(mesh->index_view.SizeInBytes / sizeof(std::uint32_t));
            batches.push_back(
                {.first = static_cast<unsigned>(first), .count = static_cast<unsigned>(end - first), .index_count = index_count});
            first = end;
        }
    }
    std::vector<CullingBatch> shadow_batches;
    if (batches_changed || caster_flags_changed) {
        shadow_batches = caster_batches(batches_changed ? batches : batches_, sections);
    }
    std::vector<unsigned> view_layers;
    bool                  refractive_layers = false;
    bool                  blended_refractive_layers = false;
    NonTriangleTopologies nontriangles;
    view_layers.reserve(sections.size());
    for (unsigned row = 0U; row < sections.size(); ++row) {
        auto const topology = sections[row].mesh->topology;
        if (topology != assets::MeshTopology::Triangles)
            nontriangles.set(static_cast<unsigned>(topology));
        if (view_layer(sections[row])) {
            view_layers.push_back(row);
            refractive_layers |= !sections[row].material.alpha_blend;
            blended_refractive_layers |= sections[row].material.alpha_blend && refractive(sections[row]);
        }
    }
    auto textures = material_textures_.prepare(sections);
    stats.texture_uploads = textures.uploads;
    std::vector<InstanceData>        new_data;
    std::vector<GpuAdvancedMaterial> new_advanced;
    new_data.reserve(sections.size());
    new_advanced.reserve(sections.size());
    for (unsigned i = 0U; i < sections.size(); ++i) {
        new_data.push_back(gpu_instance(sections[i], textures, i));
        new_advanced.push_back(gpu_advanced_material(sections[i], textures));
    }
    auto const advanced_bytes = std::as_bytes(std::span(new_advanced));
    bool const advanced_changed = !std::ranges::equal(advanced_bytes, std::as_bytes(std::span(advanced_materials_)));
    bool const surfaces_changed = !std::ranges::equal(instances_, sections, same_surface);
    bool const materials_changed =
        advanced_changed || !std::ranges::equal(instance_data_, new_data, same_gpu_material) || stats.texture_uploads != 0U;
    bool const temporal_changed = surfaces_changed || materials_changed || lights_changed || environment_changed || caster_flags_changed;

    bool probes_full_invalidation = materials_changed || lights_changed || environment_changed || caster_flags_changed;
    std::vector<scene::Bounds> probe_dirty_bounds;
    float                      probe_shadow_range = 0.0F;
    if (geometry_changed && !probes_full_invalidation) {
        bool       changed_caster = false;
        auto const append_bound = [&](SceneInstance const& instance) {
            auto const& bound = instance.bounds;
            if (!std::isfinite(bound.min.x) || !std::isfinite(bound.min.y) || !std::isfinite(bound.min.z) || !std::isfinite(bound.max.x) ||
                !std::isfinite(bound.max.y) || !std::isfinite(bound.max.z) || bound.min.x > bound.max.x || bound.min.y > bound.max.y ||
                bound.min.z > bound.max.z) {
                probes_full_invalidation = true;
                return;
            }
            probe_dirty_bounds.push_back(bound);
            changed_caster |= instance.casts_shadows;
        };
        for (std::size_t row = 0U; row < std::max(instances_.size(), sections.size()); ++row) {
            if (row < instances_.size() && row < sections.size() && same_geometry(instances_[row], sections[row])) {
                continue;
            }
            if (row < instances_.size()) {
                append_bound(instances_[row]);
            }
            if (row < sections.size()) {
                append_bound(sections[row]);
            }
        }
        if (changed_caster) {
            for (auto const& light : lights) {
                if (light.shadows == 0U) {
                    continue;
                }
                // A changed caster can affect first-hit lighting beyond a probe's own
                // trace segment. Directional or unknown shadow reach is unbounded.
                if (light.kind == 0U || !std::isfinite(light.range) || light.range <= 0.0F) {
                    probes_full_invalidation = true;
                    break;
                }
                probe_shadow_range = std::max(probe_shadow_range, light.range);
            }
        }
    }
    if (probes_full_invalidation) {
        probe_dirty_bounds.clear();
    }

    bool const                    instance_count_changed = instances_.size() != sections.size();
    std::vector<RayInstanceInput> placements;
    if (ray_queries) {
        placements.reserve(sections.size());
        for (auto const& instance : sections) {
            auto& mesh = new_meshes.at(instance.mesh.get());
            if (mesh->blas == nullptr && instance.mesh->topology == assets::MeshTopology::Triangles) {
                auto const& source = *instance.mesh;
                mesh->blas = build_ray_blas(source.vertices, source.indices,
                                            source.deformation_active && source.previous_pose_valid
                                                ? std::span<XMFLOAT3 const>(source.previous_positions)
                                                : std::span<XMFLOAT3 const>{});
            }
            placements.push_back(
                {.blas = mesh->blas, .local_to_world = instance.transform, .key = instance.id, .casts_shadows = instance.casts_shadows});
        }
    }

    struct InstanceUpdate {
        std::size_t first;
        std::size_t count;
    };
    std::vector<InstanceUpdate> updates;
    std::vector<InstanceData>   dirty_data;
    if (!instance_count_changed) {
        std::size_t first = 0U;
        while (first < instance_data_.size()) {
            if (same_instance_data(instance_data_[first], new_data[first])) {
                ++first;
                continue;
            }
            std::size_t end = first;
            do {
                dirty_data.push_back(new_data[end++]);
            } while (end < instance_data_.size() && !same_instance_data(instance_data_[end], new_data[end]));
            updates.push_back({.first = first, .count = end - first});
            first = end;
        }
    }
    auto const instance_bytes = instance_count_changed ? std::as_bytes(std::span(new_data)) : std::as_bytes(std::span(dirty_data));
    std::vector<graphics::StaticBufferUpload> uploads;
    if (instance_count_changed && !instance_bytes.empty()) {
        uploads.push_back({.bytes = instance_bytes,
                           .final_state = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                           .name = L"Scene instances",
                           .subsystem = graphics::MemorySubsystem::Scene});
    }
    auto const advanced_buffer_index = uploads.size();
    if (advanced_changed && !advanced_bytes.empty()) {
        uploads.push_back({.bytes = advanced_bytes,
                           .final_state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                           .name = L"Advanced material source rows",
                           .subsystem = graphics::MemorySubsystem::Materials});
    }
    auto const light_buffer_index = uploads.size();
    auto const local_shadow_bytes = std::as_bytes(std::span(local_shadow_views));
    bool const has_local_views = !local_shadow_views.empty();
    if (lights_changed) {
        uploads.push_back({.bytes = light_bytes,
                           .final_state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                           .name = L"Scene lights",
                           .subsystem = graphics::MemorySubsystem::Scene});
        uploads.push_back({.bytes = std::as_bytes(std::span(light_tree)),
                           .final_state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                           .name = L"Spatial light tree",
                           .subsystem = graphics::MemorySubsystem::Scene});
        if (has_local_views) {
            uploads.push_back({.bytes = local_shadow_bytes,
                               .final_state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                               .name = L"Local shadow matrices",
                               .subsystem = graphics::MemorySubsystem::Shadows});
        }
    }
    auto const                           ray_buffer_start = uploads.size();
    std::optional<RayScene::Publication> ray_publication;
    if (ray_queries) {
        ray_publication = rays_.prepare(placements, new_data, uploads, stats);
    }
    auto                           buffers = graphics::upload_static_buffers(graphics_, uploads);
    std::optional<LocalShadowMaps> pending_atlas;
    bool const local_storage_changed = std::max(1U, static_cast<unsigned>(local_shadow_views.size())) != local_shadows.layers();
    if (local_storage_changed) {
        static_cast<void>(pending_atlas.emplace(graphics_, std::exchange(local_shadow_views, {})));
    }
    std::optional<FrustumCulling::Publication> culling_publication;
    if (batches_changed) {
        culling_publication = culling_.prepare(culling_bounds, batches);
    }
    std::optional<decltype(previous_surfaces_)> still_present;
    if (surfaces_changed && !previous_surfaces_.empty()) {
        // Preserve an exact deformation predecessor. Unrelated mesh replacement
        // or a skipped pose breaks correspondence even if the durable ID stays.
        static_cast<void>(still_present.emplace());
        for (auto const& instance : sections) {
            SurfaceKey const key{.entity = instance.id, .primitive = instance.primitive};
            if (auto const found = previous_surfaces_.find(key);
                found != previous_surfaces_.end() && continuous_pose(found->second.mesh, instance.mesh)) {
                static_cast<void>(still_present->emplace(key, found->second));
            }
        }
    }
    std::vector<ID3D12Resource*> retiring;
    if (visibility_sources_changed) {
        retiring.push_back(visibility_geometry_->buffer.Get());
    }
    if (instance_count_changed && instance_buffer_ != nullptr) {
        retiring.push_back(instance_buffer_.Get());
    }
    if (advanced_changed && advanced_material_buffer_ != nullptr) {
        retiring.push_back(advanced_material_buffer_.Get());
    }
    if (environment_source_changed && environment_texture_ != nullptr) {
        retiring.push_back(environment_texture_->texture.resource.Get());
    }
    for (auto const& [source, mesh] : meshes_) {
        if (!new_meshes.contains(source)) {
            retiring.push_back(mesh->vertices.Get());
            retiring.push_back(mesh->indices.Get());
            if (mesh->previous_vertices) {
                retiring.push_back(mesh->previous_vertices.Get());
            }
        }
    }
    if (lights_changed) {
        retiring.push_back(light_buffer_.Get());
        retiring.push_back(light_tree_buffer_.Get());
        retiring.push_back(local_shadow_matrices_.Get());
        if (pending_atlas) {
            retiring.push_back(&local_shadows.resource());
        }
    }
    if (culling_publication) {
        auto const resources = culling_.retired_resources(*culling_publication);
        static_cast<void>(retiring.insert(retiring.end(), resources.begin(), resources.end()));
    }
    material_textures_.retiring_resources(textures, retiring);
    if (ray_publication) {
        rays_.retiring_resources(*ray_publication, retiring);
    }
    graphics_.defer_release(retiring);
    if (visibility_sources_changed) {
        visibility_geometry_.reset();
        D3D12_SHADER_RESOURCE_VIEW_DESC const view{
            .Format = DXGI_FORMAT_R32_TYPELESS,
            .ViewDimension = D3D12_SRV_DIMENSION_BUFFER,
            .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
            .Buffer = {.FirstElement = 0U, .NumElements = 1U, .StructureByteStride = 0U, .Flags = D3D12_BUFFER_SRV_FLAG_RAW}};
        graphics_.native().CreateShaderResourceView(nullptr, &view, srvs_.cpu(visibility_geometry_srv));
    }

    if (!updates.empty()) {
        auto                  dirty_upload = graphics_.stage_upload(instance_bytes.size());
        constexpr D3D12_RANGE no_read{.Begin = 0U, .End = 0U};
        void*                 mapped = nullptr;
        graphics::check(dirty_upload->Map(0U, &no_read, &mapped), "Map instance upload arena");
        static_cast<void>(std::ranges::copy(instance_bytes, static_cast<std::byte*>(mapped)));
        D3D12_RANGE const written{.Begin = 0U, .End = instance_bytes.size()};
        dirty_upload->Unmap(0U, &written);
        ID3D12Resource* references[] = {dirty_upload.Get(), instance_buffer_.Get()};
        graphics_.retain_upload_targets(references);
        auto&          list = graphics_.begin();
        constexpr auto vertex_state = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        constexpr auto copy_state = D3D12_RESOURCE_STATE_COPY_DEST;
        Device::transition(list, *instance_buffer_.Get(), vertex_state, copy_state);
        std::size_t source_offset = 0U;
        for (auto const [first, count] : updates) {
            auto const length = count * sizeof(InstanceData);
            list.CopyBufferRegion(instance_buffer_.Get(), first * sizeof(InstanceData), dirty_upload.Get(), source_offset, length);
            source_offset += length;
        }
        Device::transition(list, *instance_buffer_.Get(), copy_state, vertex_state);
        graphics_.submit(false);
    }
    if (instance_count_changed) {
        instance_buffer_ = instance_bytes.empty() ? ComPtr<ID3D12Resource>{} : std::move(buffers.front());
    }
    if (instance_count_changed) {
        structured_view(graphics_.native(), instance_buffer_.Get(), std::max(1U, static_cast<unsigned>(sections.size())),
                        graphics::d3d_uint<sizeof(InstanceData)>(), srvs_.cpu(visibility_instances_srv));
    }
    if (advanced_changed) {
        advanced_material_buffer_ = advanced_bytes.empty() ? ComPtr<ID3D12Resource>{} : std::move(buffers[advanced_buffer_index]);
        structured_view(graphics_.native(), advanced_material_buffer_.Get(), std::max(1U, static_cast<unsigned>(sections.size())),
                        graphics::d3d_uint<sizeof(GpuAdvancedMaterial)>(), srvs_.cpu(advanced_materials_srv));
    }
    if (culling_publication) {
        culling_.publish(std::move(*culling_publication));
    }
    stats.instance_bytes = instance_bytes.size();
    if (environment_source_changed) {
        environment_texture_ = std::move(next_environment);
        if (environment_texture_ != nullptr) {
            environment_texture_->texture.write_srv(graphics_.native(), srvs_.cpu(environment_srv));
        } else {
            constexpr D3D12_SHADER_RESOURCE_VIEW_DESC view{
                .Format = scene_color_format,
                .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
                .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
                .Texture2D = {.MostDetailedMip = 0U, .MipLevels = 1U, .PlaneSlice = 0U, .ResourceMinLODClamp = 0.0F}};
            graphics_.native().CreateShaderResourceView(nullptr, &view, srvs_.cpu(environment_srv));
        }
    }
    environment_ = std::move(pending_environment);
    bool const radiance_changed = geometry_changed || advanced_changed || stats.instance_bytes != 0U || stats.texture_uploads != 0U ||
                                  lights_changed || environment_changed || caster_flags_changed;
    if (!ray_queries && (geometry_changed || surfaces_changed || stats.instance_bytes != 0U || caster_flags_changed)) {
        rays_.invalidate();
    }
    world_bounds_ = world.bounds;

    if (batches_changed) {
        batches_ = std::move(batches);
    }
    if (batches_changed || caster_flags_changed) {
        shadow_batches_ = std::move(shadow_batches);
    }
    nontriangles_ = nontriangles;
    view_layers_ = std::move(view_layers);
    refractive_layers_ = refractive_layers;
    blended_refractive_layers_ = blended_refractive_layers;
    material_textures_.publish(std::move(textures));
    meshes_ = std::move(new_meshes);
    if (lights_changed) {
        auto const unshadowed_directionals = std::ranges::count_if(std::span(lights).subspan(1), [](AnalyticLight const& light) {
            return light.kind == 0U && light.shadows != 0U && light.shadow_slice == no_local_shadow_slice;
        });
        if (unshadowed_directionals != 0) {
            core::log_format(core::LogLevel::Warning, "renderer",
                             "{} directional lights exceed the raster shadow atlas capacity ({} layers); direct lighting remains enabled",
                             unshadowed_directionals, shadows.layer_budget());
        }
        if (pending_atlas) {
            local_shadows.swap_storage(*pending_atlas);
        } else {
            local_shadows.publish(std::move(local_shadow_views));
        }
        light_buffer_ = std::move(buffers[light_buffer_index]);
        structured_view(graphics_.native(), light_buffer_.Get(), static_cast<unsigned>(lights.size()),
                        graphics::d3d_uint<sizeof(AnalyticLight)>(), srvs_.cpu(lights_srv));
        light_tree_buffer_ = std::move(buffers[light_buffer_index + 1U]);
        structured_view(graphics_.native(), light_tree_buffer_.Get(), static_cast<unsigned>(light_tree.size()),
                        graphics::d3d_uint<sizeof(LightTreeNode)>(), srvs_.cpu(lighting_extension_srv));
        local_shadow_matrices_ = has_local_views ? std::move(buffers[light_buffer_index + 2U]) : ComPtr<ID3D12Resource>{};
        structured_view(graphics_.native(), local_shadow_matrices_.Get(),
                        std::max(1U, static_cast<unsigned>(local_shadows.matrices().size())), graphics::d3d_uint<sizeof(XMFLOAT4X4)>(),
                        srvs_.cpu(local_matrices_srv));
        local_shadows.write_srv(srvs_.cpu(local_depth_srv));
        lights_ = std::move(lights);
    }
    if (geometry_changed || surfaces_changed) {
        ++surface_revision_;
    }
    if (still_present) {
        previous_surfaces_.swap(*still_present);
    }
    medium_interfaces_ = std::ranges::any_of(sections, [](SceneInstance const& instance) {
        return !fiber_surface(instance) && (instance.material.null_interface || instance.material.medium_interface);
    });
    // Closed and explicit boundaries can change the medium along a light
    // connection. Legacy index-matched sheets can transmit a straight connection.
    complex_path_transport_ = std::ranges::any_of(sections, [](SceneInstance const& instance) {
        auto const& material = instance.material;
        return !fiber_surface(instance) &&
               (material.null_interface || material.medium_interface || material.interface_ior > 0.F || material.thickness_m > 0.F ||
                (material.transmission > 0.F && material.index_of_refraction == 1.F));
    });
    thin_path_transport_ = !complex_path_transport_ && std::ranges::any_of(sections, [](SceneInstance const& instance) {
        return !fiber_surface(instance) && (instance.material.transmission > 0.F || instance.material.diffuse_transmission > 0.F);
    });
    instances_ = std::move(sections);
    instance_data_ = std::move(new_data);
    advanced_materials_ = std::move(new_advanced);
    if (ray_publication) {
        rays_.publish(std::move(*ray_publication), std::span(buffers).subspan(ray_buffer_start));
    }

    shadows.publish(world_bounds_, direction_to_light, world.camera.near_distance_m, casters_changed,
                    local_views_changed || (lights_changed && local_storage_changed));
    return {.stats = stats,
            .radiance_changed = radiance_changed,
            .temporal_changed = temporal_changed,
            .probes_full_invalidation = probes_full_invalidation,
            .probe_dirty_bounds = std::move(probe_dirty_bounds),
            .probe_shadow_range = probe_shadow_range};
}

D3D12_GPU_VIRTUAL_ADDRESS RenderScene::surface_instances(unsigned const frame_slot) {
    auto&      slot = surface_slots_.at(frame_slot);
    auto const record_count = std::max<std::uint64_t>(1U, instances_.size());
    auto const publish = [&] {
        structured_view(graphics_.native(), slot.buffer.Get(), static_cast<unsigned>(record_count),
                        graphics::d3d_uint<sizeof(GpuSurfaceInstance)>(), srvs_.cpu(primary_instances_srv));
        return slot.buffer->GetGPUVirtualAddress();
    };
    if (slot.current_revision == surface_revision_ && slot.previous_revision == previous_surface_revision_) {
        return publish();
    }

    // Bind a real buffer even for an empty scene; no vertex shader reads that placeholder record.
    auto const bytes = record_count * sizeof(GpuSurfaceInstance);
    if (bytes > slot.capacity) {
        auto const capacity = std::bit_ceil(record_count) * sizeof(GpuSurfaceInstance);
        slot.buffer = graphics::create_buffer(graphics_.native(), capacity, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                              L"View surface instances", graphics::MemorySubsystem::Scene);
        slot.capacity = capacity;
    }

    constexpr D3D12_RANGE no_read{.Begin = 0U, .End = 0U};
    void*                 mapped = nullptr;
    graphics::check(slot.buffer->Map(0U, &no_read, &mapped), "Map view surface instances");
    auto* records = static_cast<GpuSurfaceInstance*>(mapped);
    if (instances_.empty()) {
        records[0] = {};
    }
    for (std::size_t i = 0U; i < instances_.size(); ++i) {
        auto const& instance = instances_[i];
        auto const  previous = previous_surfaces_.find({.entity = instance.id, .primitive = instance.primitive});
        bool const  has_previous = previous != previous_surfaces_.end() && continuous_pose(previous->second.mesh, instance.mesh);
        bool const  previous_pose = has_previous && previous->second.mesh != instance.mesh;
        records[i] = {.previous_transform = has_previous ? previous->second.transform : instance.transform,
                      .entity_id = {static_cast<std::uint32_t>(instance.id), static_cast<std::uint32_t>(instance.id >> 32)},
                      .has_previous = has_previous ? (previous_pose ? 3U : 1U) : 0U,
                      .geometry_offset = visibility_geometry_ && visibility_geometry_->atlas->contains(*instance.mesh)
                                             ? visibility_geometry_->atlas->offset(*instance.mesh)
                                             : 0U};
    }
    D3D12_RANGE const written{.Begin = 0U, .End = bytes};
    slot.buffer->Unmap(0U, &written);
    slot.current_revision = surface_revision_;
    slot.previous_revision = previous_surface_revision_;
    return publish();
}

void RenderScene::finish_surface_frame() {
    if (previous_surface_revision_ == surface_revision_) {
        return;
    }
    decltype(previous_surfaces_) next;
    next.reserve(instances_.size());
    for (auto const& instance : instances_) {
        if (instance.id != 0U) {
            static_cast<void>(next.emplace(SurfaceKey{.entity = instance.id, .primitive = instance.primitive},
                                           PreviousSurface{.mesh = instance.mesh, .transform = instance.transform}));
        }
    }
    previous_surfaces_ = std::move(next);
    previous_surface_revision_ = surface_revision_;
}

void RenderScene::reset_surface_history() {
    previous_surfaces_.clear();
    previous_surface_revision_ = 0U;
}

void RenderScene::draw(ID3D12GraphicsCommandList& list, bool const use_culling, bool const include_view_layers) const {
    draw_batches(list, batches_, use_culling, !include_view_layers);
}

void RenderScene::draw(ID3D12GraphicsCommandList& list, bool const use_culling, PrimitivePipelines const& pipelines,
                       bool const include_view_layers, bool const nontriangles_only, GeometryDrawCounts* recorded_draws) const {
    draw_batches(list, batches_, use_culling, !include_view_layers, &pipelines, nontriangles_only, recorded_draws);
}

std::vector<ViewLayerDraw> RenderScene::view_layers(XMMATRIX const& camera_view) const {
    std::vector<ViewLayerDraw> layers;
    layers.reserve(view_layers_.size());
    for (auto const row : view_layers_) {
        auto const& instance = instances_[row];
        auto const& bounds = instance.bounds;
        auto const  center = XMVectorScale(XMVectorAdd(XMLoadFloat3(&bounds.min), XMLoadFloat3(&bounds.max)), 0.5F);
        auto const  kind = !instance.material.alpha_blend ? ViewLayerKind::Refraction
                           : refractive(instance)         ? ViewLayerKind::BlendedRefraction
                                                          : ViewLayerKind::Blend;
        // Tajs cameras look along +Z. Preserve document order at equal depth.
        layers.push_back({.row = row, .depth = XMVectorGetZ(XMVector3TransformCoord(center, camera_view)), .kind = kind});
    }
    std::ranges::sort(
        layers, [](ViewLayerDraw const& a, ViewLayerDraw const& b) { return a.depth == b.depth ? a.row < b.row : a.depth > b.depth; });
    return layers;
}

void RenderScene::draw_view_layer(ID3D12GraphicsCommandList& list, unsigned const row, PrimitivePipelines const& pipelines) const {
    auto const&                    instance = instances_.at(row);
    auto const&                    mesh = meshes_.at(instance.mesh.get());
    D3D12_VERTEX_BUFFER_VIEW const instance_view{.BufferLocation = instance_buffer_->GetGPUVirtualAddress(),
                                                 .SizeInBytes = static_cast<UINT>(instances_.size() * sizeof(InstanceData)),
                                                 .StrideInBytes = graphics::d3d_uint<sizeof(InstanceData)>()};
    list.IASetVertexBuffers(1U, 1U, &instance_view);
    list.IASetVertexBuffers(0U, 1U, &mesh->vertex_view);
    list.IASetVertexBuffers(2U, 1U, &mesh->previous_vertex_view);
    list.IASetIndexBuffer(&mesh->index_view);
    list.SetPipelineState(pipelines[static_cast<unsigned>(instance.mesh->topology)]);
    list.IASetPrimitiveTopology(primitive_topology(instance.mesh->topology));
    list.DrawIndexedInstanced(static_cast<UINT>(mesh->index_view.SizeInBytes / sizeof(std::uint32_t)), 1U, 0U, 0, row);
    list.IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
}

void RenderScene::draw_shadows(ID3D12GraphicsCommandList& list) const { draw_batches(list, shadow_batches_, false); }

void RenderScene::draw_batches(ID3D12GraphicsCommandList& list, std::span<CullingBatch const> const batches, bool const use_culling,
                               bool const opaque_only, PrimitivePipelines const* pipelines, bool const nontriangles_only,
                               GeometryDrawCounts* recorded_draws) const {
    if (batches.empty()) {
        return;
    }
    D3D12_VERTEX_BUFFER_VIEW const instance_view =
        use_culling ? culling_.vertex_view()
                    : D3D12_VERTEX_BUFFER_VIEW{.BufferLocation = instance_buffer_->GetGPUVirtualAddress(),
                                               .SizeInBytes = static_cast<UINT>(instances_.size() * sizeof(InstanceData)),
                                               .StrideInBytes = graphics::d3d_uint<sizeof(InstanceData)>()};
    list.IASetVertexBuffers(1U, 1U, &instance_view);
    for (unsigned index = 0U; index < batches.size(); ++index) {
        auto const& batch = batches[index];
        auto const& instance = instances_[batch.first];
        bool const  triangles = instance.mesh->topology == assets::MeshTopology::Triangles;
        if ((!pipelines && !triangles) || (nontriangles_only && triangles))
            continue;
        if (opaque_only && view_layer(instance)) {
            continue;
        }
        auto const& mesh = meshes_.at(instance.mesh.get());
        list.IASetVertexBuffers(0U, 1U, &mesh->vertex_view);
        list.IASetVertexBuffers(2U, 1U, &mesh->previous_vertex_view);
        list.IASetIndexBuffer(&mesh->index_view);
        if (pipelines)
            list.SetPipelineState((*pipelines)[static_cast<unsigned>(instance.mesh->topology)]);
        list.IASetPrimitiveTopology(primitive_topology(instance.mesh->topology));
        if (use_culling) {
            culling_.draw(list, index);
        } else {
            list.DrawIndexedInstanced(batch.index_count, batch.count, 0U, 0, batch.first);
        }
        if (recorded_draws != nullptr) {
            switch (instance.mesh->topology) {
                case assets::MeshTopology::Triangles:
                    ++recorded_draws->triangles;
                    break;
                case assets::MeshTopology::Lines:
                    ++recorded_draws->lines;
                    break;
                case assets::MeshTopology::Points:
                    ++recorded_draws->points;
                    break;
            }
            recorded_draws->indirect += use_culling ? 1U : 0U;
        }
    }
    list.IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
}
} // namespace tajs::renderer
