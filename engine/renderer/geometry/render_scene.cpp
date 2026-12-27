#include "engine/renderer/geometry/render_scene.h"
#include "engine/renderer/geometry/mesh_lod.h"
#include "engine/renderer/geometry/vertex_stream.h"
#include "engine/renderer/geometry/geometry_correspondence.h"
#include "engine/renderer/geometry/geometry_contract.h"
#include "engine/renderer/visibility/clip_bounds.h"
#include "engine/assets/mesh_detail.h"
#include "engine/assets/terrain.h"
#include "engine/core/log.h"
#include "engine/core/tasks.h"
#include <atomic>

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/memory/admission.h"
#include "engine/graphics/memory/static_upload.h"
#include "engine/graphics/resources/resource.h"
#include "engine/renderer/frame/frame_layout.h"
#include "engine/renderer/shadows/shadow_system.h"
#include "engine/renderer/emitters/light_tree.h"
#include "engine/renderer/transport/path_data.h"
#include "engine/renderer/visibility/visibility_geometry.h"
#include "engine/scene/document.h"

#include <algorithm>
#include <unordered_set>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <unordered_map>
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
              .final_state = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE,
              .name = L"Mesh vertices",
              .subsystem = graphics::MemorySubsystem::Geometry},
             {.bytes = index_bytes,
              .final_state = D3D12_RESOURCE_STATE_INDEX_BUFFER | D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE,
              .name = L"Mesh indices",
              .subsystem = graphics::MemorySubsystem::Geometry}}};
}

void bind_vertex_streams(ID3D12GraphicsCommandList& list, RenderMesh const& mesh) {
    auto const& vertex = mesh.vertex_view;
    // Bind whole records even when the last vertex is addressed. For
    // broadcast streams the final prefix and shared tail form one record.
    auto attributes = vertex;
    if (vertex.StrideInBytes == vertex_prefix) {
        attributes.BufferLocation += vertex.SizeInBytes - vertex_prefix;
        attributes.SizeInBytes = sizeof(Vertex);
        attributes.StrideInBytes = 0U;
    }
    D3D12_VERTEX_BUFFER_VIEW const streams[]{mesh.previous_vertex_view, attributes};
    list.IASetVertexBuffers(0U, 1U, &vertex);
    list.IASetVertexBuffers(2U, 2U, streams);
}

bool position_coverage(SceneInstance const& row) {
    return row.mesh_clusters && row.mesh_clusters->position_indices && !row.material.alpha_blend && !(row.material.alpha_cutoff > 0.F);
}

bool same_mesh(SceneInstance const& left, SceneInstance const& right) {
    return left.readers.camera == right.readers.camera && left.mesh == right.mesh && left.mesh_clusters == right.mesh_clusters &&
           position_coverage(left) == position_coverage(right);
}

bool continuous_pose(std::shared_ptr<assets::MeshAsset const> const& previous, std::shared_ptr<assets::MeshAsset const> const& current) {
    return previous == current ||
           (current->deformation_active && current->previous_pose_valid && current->previous_pose_source.lock() == previous);
}

bool constant_metal(assets::SurfaceMaterial const& material) {
    return !material.specular_glossiness && material.metallic == 1.0F && !material.metallic_roughness_texture.image &&
           !material.metallic_texture.image && !material.masked_layer && !material.masked_layer2;
}

bool refractive(SceneInstance const& instance) {
    auto const& material = instance.material;
    return !instance.fiber_surface() && instance.mesh->shading != assets::MeshShading::Unlit && !material.unlit &&
           !constant_metal(material) && material.transmission > 0.0F &&
           (material.interface_ior > 0.0F || material.index_of_refraction >= 1.0F);
}

bool view_layer(SceneInstance const& instance) { return instance.material.alpha_blend || refractive(instance); }

std::uint32_t sidedness(SceneInstance const& instance) {
    // Mode 2 uses the geometry's outward normals on both sides.
    return instance.accepts_back_faces() ? (instance.authored_outward_normals ? 2U : 1U) : 0U;
}

// Bit zero enables shadow projections. Bit one excludes camera projections.
unsigned projection_flags(GeometryReaders readers) { return (readers.caster ? 1U : 0U) | (readers.camera ? 0U : 2U); }

CullingBounds placement_bounds(SceneInstance const& row, GeometryReaders readers, unsigned cluster_index) {
    if (cluster_index == ~0U)
        return {row.bounds.min, row.bounds.max, projection_flags(readers)};
    auto const&       cluster = row.mesh_clusters->clusters.at(cluster_index);
    assets::MeshAsset local_box;
    local_box.min = cluster.min;
    local_box.max = cluster.max;
    auto const  transform = XMLoadFloat4x4(&row.transform);
    auto const  box = scene::mesh_bounds(local_box, transform);
    float const error = cluster.shadow_error_m > 0.F ? cluster.shadow_error_m * geometry_transform_scale(transform) : 0.F;
    return {box.min, box.max, projection_flags(readers), error};
}

void visibility_commands(std::span<SceneInstance const> sections, std::span<GeometryRow const> membership, std::span<CullingBatch> batches,
                         std::vector<CullingBounds>& bounds, std::vector<CullingCommand>& commands) {
    // Reserve room for one full-mesh draw per remaining batch. If a heavily
    // instanced mesh would overflow the visibility budget, cull whole instances.
    constexpr std::size_t row_limit = std::numeric_limits<UINT>::max() / sizeof(InstanceData);
    constexpr std::size_t extra_bytes = sizeof(CullingBounds) + sizeof(CullingCommand) + sizeof(IdentityDraw);
    std::size_t           extra_rows = std::min(row_limit - sections.size(), 16U * 1024U * 1024U / extra_bytes);
    bounds.reserve(sections.size());
    commands.reserve(batches.size());
    unsigned ancestor_base = 0, forest_end = 0, terminal_end = 0;
    for (auto& batch : batches) {
        batch.first_command = static_cast<unsigned>(commands.size());
        auto const  rows = sections.subspan(batch.first, batch.count);
        auto const& clustered = rows.front().mesh_clusters;
        auto const  count = clustered ? clustered->clusters.size() : 0U;
        // An upper cut is atomic across all page rows of one placement.
        // Preflight the complete command cost before attaching any parent.
        // On denial all sibling runs draw only their terminal prefixes.
        if (clustered && clustered->forest_pages) {
            auto const n = clustered->forest_pages;
            // publish_mesh_choices groups equal page meshes into runs, keeping
            // placement order identical across sibling batches.
            auto const siblings = batches.subspan(static_cast<std::size_t>(&batch - batches.data()));
            if (n > siblings.size() || !clustered->ancestor_count || clustered->ancestor_count >= count)
                throw std::invalid_argument("Incomplete page forest.");
            std::size_t extra = 0;
            for (unsigned i = 0; i < n; ++i) {
                auto const& run = siblings[i];
                auto const& page = sections[run.first];
                if (run.count != batch.count || page.mesh_page != i + 1 || !page.mesh_clusters || page.mesh_clusters->clusters.empty() ||
                    (page.mesh_clusters->page_parent != ~0U && page.mesh_clusters->page_parent >= clustered->ancestor_count))
                    throw std::invalid_argument("Incompatible page forest runs.");
                extra += page.mesh_clusters->clusters.size() - 1;
            }
            if (extra > extra_rows / batch.count) {
                terminal_end = batch.first + n * batch.count;
            } else {
                ancestor_base = batch.first_command + static_cast<unsigned>(count) - clustered->ancestor_count;
                forest_end = batch.first + n * batch.count;
            }
        }
        bool const linked = batch.first < forest_end;
        if (batch.first < terminal_end || (!linked && count < 2) || count - 1 > extra_rows / batch.count) {
            // The terminal prefix is a complete cut even when the per-view
            // command budget cannot admit every replacement candidate.
            batch.index_count = terminal_indices(clustered.get(), batch.index_count);
            commands.push_back({static_cast<unsigned>(bounds.size()), batch.count, batch.index_count, batch.first, 0U});
            for (unsigned i = 0; i < batch.count; ++i) {
                bounds.push_back(placement_bounds(rows[i], membership[batch.first + i].readers, ~0U));
            }
            continue;
        }
        extra_rows -= (count - 1) * batch.count;
        batch.command_count = static_cast<unsigned>(count);
        batch.cluster_bounds = true;
        unsigned end = 0;
        for (auto const& cluster : clustered->clusters) {
            if (cluster.first_index != end || cluster.index_count > batch.index_count - end) {
                throw std::invalid_argument("Mesh clusters must partition the source index buffer.");
            }
            end += cluster.index_count;
            commands.push_back({static_cast<unsigned>(bounds.size()), batch.count, cluster.index_count, batch.first, cluster.first_index});
            if (cluster.parent != ~0U) {
                if (cluster.parent >= count || batch.first_command + cluster.parent < commands.size())
                    throw std::invalid_argument("Invalid replacement group parent.");
                commands.back().parent = batch.first_command + cluster.parent;
            } else if (linked && clustered->page_parent != ~0U &&
                       commands.size() - batch.first_command <= count - clustered->ancestor_count) {
                commands.back().parent = ancestor_base + clustered->page_parent;
            }
            commands.back().refine_below_w = cluster.refine_below_w;
            auto const cluster_index = static_cast<unsigned>(commands.size() - 1) - batch.first_command;
            for (unsigned i = 0; i < batch.count; ++i)
                bounds.push_back(placement_bounds(rows[i], membership[batch.first + i].readers, cluster_index));
        }
        if (end != batch.index_count) {
            throw std::invalid_argument("Mesh clusters must cover the entire index buffer.");
        }
    }
}

std::vector<CullingBatch> caster_batches(std::span<CullingBatch const> const batches, std::span<GeometryRow const> membership) {
    std::vector<CullingBatch> result;
    result.reserve(batches.size());
    for (auto const& batch : batches) {
        auto const end = batch.first + batch.count;
        auto       cursor = batch.first;
        while (cursor < end) {
            while (cursor < end && !membership[cursor].readers.caster) {
                ++cursor;
            }
            auto const first = cursor;
            while (cursor < end && membership[cursor].readers.caster) {
                ++cursor;
            }
            if (cursor != first) {
                result.push_back({.first = first,
                                  .count = cursor - first,
                                  .index_count = batch.index_count,
                                  .first_index = batch.first_index,
                                  .base_vertex = batch.base_vertex,
                                  .pool = batch.pool});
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
    return left.surface_key() == right.surface_key() && continuous_pose(left.mesh, right.mesh);
}

bool exact_shadow_source(SceneInstance const& row) {
    return row.readers.rays && !row.readers.camera && row.casts_shadows && !row.mesh_page && row.mesh &&
           assets::static_mesh_candidate(*row.mesh) && !row.mesh->morph_pose && !row.terrain_lods && !row.displaced &&
           !row.material.displacement_steps && !requires_exact_surface(row) && !has_proxy_triangles(row);
}

bool same_gpu_material(InstanceData const& left, InstanceData const& right) {
    constexpr auto start = offsetof(InstanceData, color_opacity);
    return std::ranges::equal(std::as_bytes(std::span(&left, 1U)).subspan(start), std::as_bytes(std::span(&right, 1U)).subspan(start));
}

ParticleInstanceStatus stage_particles(Device& device, scene::RenderWorldSnapshot& world, bool exact) {
    if (!world.particle_batch || !world.particle_batch->count) {
        world.particle_batch.reset();
        return {};
    }
    auto const& batch = *world.particle_batch;
    auto const& source = batch.prototype;
    scene::validate_particle_emitter(batch.emitter);
    if (!source.mesh || !batch.emitter.rate || batch.count > scene::particle_emitter_limit || batch.newest < batch.count ||
        !(batch.fraction >= 0.0 && batch.fraction < 1.0))
        throw std::invalid_argument("Invalid immutable particle publication.");
    auto const cpu = [&](ParticleRoute reason) {
        auto const count = batch.count;
        scene::materialize_particles(world);
        return ParticleInstanceStatus{.route = reason, .count = count};
    };
    if (exact)
        return cpu(ParticleRoute::CpuExact);
    if (!world.sections.empty() || world.cell_source)
        return cpu(ParticleRoute::CpuMixed);
    if (view_layer(source))
        return cpu(ParticleRoute::CpuLayer);
    if (source.mesh->deformation_active || source.mesh->topology != assets::MeshTopology::Triangles || source.mesh_clusters ||
        source.terrain_lods)
        return cpu(ParticleRoute::CpuMesh);

    if (!device.optional_resources_enabled())
        return cpu(ParticleRoute::CpuBudget);

    // CPU consumers see conservative metadata only. Real transforms, normals
    // and tight per-particle bounds are generated together in one dispatch.
    world.bounds = scene::particle_bounds(batch);
    world.sections.assign(batch.count, source);
    for (unsigned index = 0; index < batch.count; ++index) {
        world.sections[index].primitive = batch.primitive(index);
        world.sections[index].bounds = world.bounds;
    }
    return {.route = ParticleRoute::Gpu, .count = batch.count};
}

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
    bool const  hair = instance.fiber_surface();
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
    // The tangent chart belongs to the evaluated mesh, independent of
    // material overrides and of the page selected by each consumer.
    unsigned const tangent_chart = instance.mesh->tangent_texcoord == 1 ? 256U : 0U;
    // Ray traversal classifies constant metals without fetching the advanced payload.
    unsigned const metal_flag = !hair && constant_metal(m) ? 512U : 0U;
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
        .diffuse_transmission = {diffuse.x, diffuse.y, diffuse.z, static_cast<float>(coverage | workflow | tangent_chart | metal_flag)},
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

// A cached caster and a fresh draw must choose the same stochastic
// coverage even if unrelated camera rows moved the physical instance.
std::uint32_t placement_coverage_seed(SceneInstance const& instance) {
    std::uint32_t seed = 2166136261U;
    auto const    mix = [&](std::uint32_t word) { seed = (seed ^ word) * 16777619U; };
    for (auto id : {instance.id, instance.foliage_owner}) {
        mix(static_cast<std::uint32_t>(id));
        mix(static_cast<std::uint32_t>(id >> 32U));
    }
    mix(instance.primitive);
    return seed;
}

GpuAdvancedMaterial gpu_advanced_material(SceneInstance const& instance, MaterialTextures::Publication const& textures) {
    using assets::TextureColorSpace;
    auto const&         material = instance.material;
    GpuAdvancedMaterial result{
        .iridescence = {material.iridescence, material.iridescence_ior, material.iridescence_thickness_min_nm,
                        material.iridescence_thickness_max_nm},
        .anisotropy_glossiness = {material.anisotropy, material.anisotropy_rotation, material.glossiness,
                                  material.specular_glossiness && !instance.fiber_surface() ? 1.0F : 0.0F},
        .maps = {textures.binding(material.iridescence_texture, TextureColorSpace::Linear),
                 textures.binding(material.iridescence_thickness_texture, TextureColorSpace::Linear),
                 textures.binding(material.anisotropy_texture, TextureColorSpace::Linear),
                 textures.binding(material.specular_glossiness_texture, TextureColorSpace::SRgb)},
        .scatter_retroreflection = {material.scatter, material.scatter_anisotropy, material.retroreflection, material.bump_scale},
        .multiscatter_color = {material.multiscatter_color.x, material.multiscatter_color.y, material.multiscatter_color.z},
        .coverage_seed = material.alpha_blend ? placement_coverage_seed(instance) : 0U,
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
        result.modifier_metallic_maps[2] = textures.binding(layer->metallic_map, TextureColorSpace::Linear);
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
        result.modifier_metallic_maps[3] = textures.binding(layer->metallic_map, TextureColorSpace::Linear);
        result.masked2_maps = {
            textures.binding(layer->mask, TextureColorSpace::Linear), textures.binding(layer->color_map, TextureColorSpace::SRgb),
            textures.binding(layer->metallic_roughness_map, TextureColorSpace::Linear),
            instance.mesh->shading == assets::MeshShading::Surface && instance.mesh->topology == assets::MeshTopology::Triangles
                ? textures.binding(layer->normal_map, TextureColorSpace::Linear)
                : 0U};
    }
    result.modifier_metallic_maps[1] = textures.binding(material.metallic_texture, TextureColorSpace::Linear);
    result.modifier_metallic_maps[0] = textures.binding(material.paint_modifiers, TextureColorSpace::Linear);
    return result;
}
} // namespace

void RenderScene::trace_geometry(GeometryTrace& trace, std::span<SceneInstance const> original) const {
    trace.surface_revision = surface_revision_;
    trace.previous_surface_revision = previous_surface_revision_;
    std::unordered_map<SurfaceKey, assets::MeshAsset const*, SurfaceKeyHash> sources;
    for (auto const& section : original) {
        auto key = logical_surface(section.surface_key());
        auto [it, inserted] = sources.try_emplace(key, section.mesh.get());
        if (!inserted && it->second != section.mesh.get())
            it->second = nullptr;
    }
    auto hash = [](std::span<std::byte const> bytes, std::uint64_t value = 14695981039346656037ULL) {
        for (auto byte : bytes)
            value = (value ^ std::to_integer<unsigned>(byte)) * 1099511628211ULL;
        return value;
    };
    std::unordered_map<ID3D12Resource*, std::size_t>            allocations;
    std::unordered_map<assets::MeshAsset const*, std::uint64_t> fingerprints;
    auto                                                        fingerprint = [&](assets::MeshAsset const& mesh) {
        auto [it, inserted] = fingerprints.try_emplace(&mesh);
        if (inserted) {
            auto const vertices = hash(std::as_bytes(std::span(mesh.vertices)));
            it->second = hash(std::as_bytes(std::span(mesh.indices)), vertices);
        }
        return it->second;
    };
    // Current and previous poses share the same local-position digest. An
    // attribute-only edit must not look like motion. Hash shared poses once.
    struct PoseDigests {
        std::uint64_t current = 14695981039346656037ULL;
        std::uint64_t previous = 0;
    };
    std::unordered_map<assets::MeshAsset const*, PoseDigests> poses;
    auto&                                                     rows = trace.rows;
    rows.reserve(instances_.size());
    for (auto const& source : instances_) {
        auto const index = rows.size();
        auto&      row = rows.emplace_back();
        row.logical = records_.rows()[index];
        row.key = source.surface_key();
        row.residency = source.page_residency;
        row.lod = source.static_mesh_lod;
        row.casts_shadows = source.casts_shadows;
        row.transform_hash = hash(std::as_bytes(std::span(&source.transform, 1)));
        if (index < instance_data_.size()) {
            auto bytes = std::as_bytes(std::span(&instance_data_[index], 1));
            row.material_hash = hash(bytes.subspan(offsetof(InstanceData, color_opacity)));
            if (index < advanced_materials_.size())
                row.material_hash = hash(std::as_bytes(std::span(&advanced_materials_[index], 1)), row.material_hash);
        }
        if (!source.mesh)
            continue;
        row.geometry_hash = fingerprint(*source.mesh);
        auto        key = logical_surface(row.key);
        auto const  logical = sources.find(key);
        auto const* evaluated = logical != sources.end() ? logical->second : source.mesh.get();
        if (evaluated) {
            auto const& pose = evaluated->morph_pose;
            bool const  recipe = pose && pose->bind && pose->evaluated.lock().get() == evaluated;
            row.source_hash = fingerprint(recipe ? *pose->bind : *evaluated);
            auto [digest, inserted] = poses.try_emplace(evaluated);
            auto& positions = digest->second;
            if (inserted) {
                for (auto const& vertex : evaluated->vertices)
                    positions.current = hash(std::as_bytes(std::span(&vertex.position, 1)), positions.current);
                if (evaluated->previous_pose_valid && !evaluated->previous_positions.empty())
                    positions.previous = hash(std::as_bytes(std::span(evaluated->previous_positions)));
            }
            row.pose_hash = positions.current;
            row.previous_positions_hash = positions.previous;
        }
        if (auto found = meshes_.find(source.mesh.get()); found != meshes_.end() && found->second) {
            auto const& mesh = *found->second;
            if (mesh.vertices) {
                row.vertex_allocation = allocations.try_emplace(mesh.vertices.Get(), allocations.size() + 1).first->second;
                row.vertex_offset = mesh.vertex_view.BufferLocation - mesh.vertices->GetGPUVirtualAddress() +
                                    std::uint64_t(mesh.base_vertex) * mesh.vertex_view.StrideInBytes;
            }
            if (mesh.indices) {
                row.index_allocation = allocations.try_emplace(mesh.indices.Get(), allocations.size() + 1).first->second;
                row.index_offset = mesh.index_view.BufferLocation - mesh.indices->GetGPUVirtualAddress() +
                                   std::uint64_t(mesh.first_index) * (mesh.index_view.Format == DXGI_FORMAT_R16_UINT ? 2U : 4U);
            }
        }
    }
}

unsigned RenderScene::source_triangle(SceneInstance const& row, unsigned local) {
    return triangle_correspondence(row, local).source_triangle.value_or(~0U);
}

static bool back_receiver(SceneInstance const& row) {
    auto const& m = row.material;
    return !row.fiber_surface() && (m.diffuse_transmission > 0.F || (m.transmission > 0.F && m.scatter > 0.F));
}

bool RenderScene::has_back_receiver(std::span<SceneInstance const> sections) { return std::ranges::any_of(sections, back_receiver); }

void RenderScene::TransportCounts::apply(SceneInstance const& row, int delta) {
    auto const& m = row.material;
    bool const  layer = view_layer(row);
    if (layer) {
        bool const refracts = !m.alpha_blend || refractive(row);
        if (row.readers.camera && !m.alpha_blend)
            refractive_layers += delta;
        if (row.readers.camera && m.alpha_blend && refracts)
            blended_refractive_layers += delta;
        if (refracts && m.interface_ior > 0.F && !m.null_interface)
            explicit_optical_interfaces += delta;
    }
    // Compact resolve supports only the isotropic substrate.
    auto const sheen = m.sheen_color;
    if (row.fiber_surface() || m.coat != 0.F || sheen.x != 0.F || sheen.y != 0.F || sheen.z != 0.F || m.transmission != 0.F ||
        m.diffuse_transmission != 0.F || m.scatter != 0.F || m.iridescence != 0.F || m.anisotropy != 0.F || m.retroreflection != 0.F ||
        m.medium_interface || m.null_interface || m.interface_ior != 0.F)
        extended_material += delta;
    if (row.fiber_surface() || (row.mesh->shading != assets::MeshShading::Unlit && !m.unlit && !m.null_interface &&
                                (layer || m.anisotropy > 0.F || m.retroreflection > 0.F)))
        unsupported_reflection_lobes += delta;

    if (m.medium_inside_density || m.medium_outside_density)
        density += delta;
    if (m.medium_inside_spectrum || m.medium_outside_spectrum)
        spectra += delta;
    if (row.fiber_surface())
        return;
    if (back_receiver(row))
        back += delta;
    bool const boundary = m.null_interface || m.medium_interface;
    if (boundary)
        interfaces += delta;
    // Keep thin candidates even when a complex boundary overrides them.
    // Removing the final boundary must restore the remaining thin surfaces.
    if (boundary || m.interface_ior > 0.F || m.thickness_m > 0.F || (m.transmission > 0.F && m.index_of_refraction == 1.F))
        complex += delta;
    if (m.transmission > 0.F || m.diffuse_transmission > 0.F)
        thin += delta;
}

unsigned RenderScene::environment_peak_count() const { return environment_texture_ ? environment_texture_->peak_count : 0; }

RenderScene::RenderScene(RenderResources& resources, std::filesystem::path const& assets, graphics::DescriptorHeap const& srvs,
                         scene::RayGeometryMode ray_geometry_mode, scene::RayBuildSettings ray_build)
    : resources_(resources), graphics_(resources.device()), srvs_(srvs), material_textures_(resources, srvs, material_texture_srv),
      culling_(graphics_, assets), rays_(resources_, srvs, assets), ray_geometry_mode_(ray_geometry_mode), ray_build_(ray_build),
      split_ray_geometry_(ray_geometry_mode == scene::RayGeometryMode::SplitDeformations), particle_shaders_(assets) {
    auto&                                     device = graphics_.native();
    constexpr D3D12_SHADER_RESOURCE_VIEW_DESC null_environment{
        .Format = scene_color_format,
        .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
        .Texture2D = {.MostDetailedMip = 0U, .MipLevels = 1U, .PlaneSlice = 0U, .ResourceMinLODClamp = 0.0F}};
    device.CreateShaderResourceView(nullptr, &null_environment, srvs_.cpu(environment_srv));
    device.CreateShaderResourceView(nullptr, &null_environment, srvs_.cpu(environment_filter_srv));
    resources_.environment_ggx().write_srv(device, srvs_.cpu(environment_ggx_srv));
    structured_view(device, nullptr, 1U, graphics::d3d_uint<sizeof(AnalyticLight)>(), srvs_.cpu(lights_srv));
    structured_view(device, nullptr, 1U, graphics::d3d_uint<sizeof(LightTreeNode)>(), srvs_.cpu(lighting_extension_srv));
    structured_view(device, nullptr, 1U, graphics::d3d_uint<sizeof(XMFLOAT4X4)>(), srvs_.cpu(local_matrices_srv));
    structured_view(device, nullptr, 1U, graphics::d3d_uint<sizeof(GpuAdvancedMaterial)>(), srvs_.cpu(advanced_materials_srv));
    structured_view(device, nullptr, 1U, graphics::d3d_uint<sizeof(PathWord)>(), srvs_.cpu(path_data_srv));
    core::log_format(core::LogLevel::Info, "renderer", "Render scene ready with {} material texture slots", MaterialTextures::slot_count);
}

unsigned RenderScene::prepare_path_data(ID3D12GraphicsCommandList& list, bool sample_emitters, PathMediaTables media) {
    // A media-only upload leaves the emitter count unknown until first use.
    // A complete table can serve both modes by hiding the emitter count.
    if (path_media_.covers(media) && (!sample_emitters || mesh_light_count_)) {
        return sample_emitters ? *mesh_light_count_ : 0U;
    }
    auto const lights = sample_emitters ? build_mesh_lights(instances_) : std::vector<MeshLight>{};
    auto const count = static_cast<unsigned>(lights.size());
    if (sample_emitters && lights.empty() && path_media_.covers(media)) {
        mesh_light_count_ = 0U;
        return 0U;
    }
    auto const words = build_path_data(instances_, lights, media);
    if (!words.empty()) {
        auto const bytes = std::as_bytes(std::span(words));
        auto       buffer = graphics::create_buffer(graphics_.native(), bytes.size(), D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON,
                                                    L"Path emitters and media", graphics::MemorySubsystem::RayTracing);
        auto       staging = graphics_.upload(bytes);
        ID3D12Resource* resources[]{buffer.Get(), staging.Get()};
        graphics_.retain_upload_targets(resources);
        list.CopyBufferRegion(buffer.Get(), 0U, staging.Get(), 0U, bytes.size());
        graphics::Device::transition(list, *buffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
        if (path_data_) {
            ID3D12Resource* retired[]{path_data_.Get()};
            graphics_.defer_release(retired);
        }
        structured_view(graphics_.native(), buffer.Get(), static_cast<unsigned>(words.size()), graphics::d3d_uint<sizeof(PathWord)>(),
                        srvs_.cpu(path_data_srv));
        path_data_ = std::move(buffer);
    }
    path_media_ = media;
    mesh_light_count_ = sample_emitters ? std::optional{count} : std::nullopt;
    return count;
}

std::vector<std::shared_ptr<assets::MeshAsset const>> RenderScene::visibility_sources(bool layers) const {
    std::vector<std::shared_ptr<assets::MeshAsset const>> sources;
    sources.reserve(meshes_.size());
    std::unordered_set<assets::MeshAsset const*> camera_meshes;
    for (auto const& row : instances_) {
        // Match draw_batches. Ordered layers use their own vertex streams.
        // Raster path integration can instead resolve those same triangles.
        if (row.readers.camera && (layers || !view_layer(row)))
            camera_meshes.insert(row.mesh.get());
    }
    for (auto const& [source, mesh] : meshes_) {
        if (source->topology == assets::MeshTopology::Triangles && (particles_ || camera_meshes.contains(source)))
            sources.push_back(mesh->source);
    }
    return sources;
}

std::uint64_t RenderScene::visibility_bytes(bool layers) const {
    auto& cached = visibility_bytes_[layers];
    if (!cached) {
        std::uint64_t bytes = 0;
        auto const    sources = visibility_sources(layers);
        bool          direct = true, animated = false;
        // Count immutable pools once. Reserve two views per independently
        // replaceable stream even when several pages share pinned backing today.
        if (sources.size() > geometry_descriptor_count / 3) {
            std::unordered_set<ID3D12Resource*> pools;
            std::size_t                         independent = 0;
            for (auto const& source : sources) {
                auto const& mesh = *meshes_.at(source.get());
                if (mesh.pooled) {
                    pools.insert(mesh.vertices.Get());
                    pools.insert(mesh.indices.Get());
                } else {
                    ++independent;
                    if (mesh.previous_vertices)
                        pools.insert(mesh.previous_vertices.Get());
                }
            }
            direct = pools.size() + 2 * independent <= geometry_descriptor_count;
        }
        for (auto const& source : sources) {
            animated |= source->deformation_active;
            bytes +=
                PackedVisibilityGeometry::required_bytes(*source, meshes_.at(source.get())->vertex_view.StrideInBytes == vertex_prefix);
        }
        // Small raster-only sets may keep their packed fast path. When rays
        // join, use the same resident streams for all three readers.
        bool const shared = ray_build_.share_indexed_triangles && (rays_.has_geometry() || ray_build_pending_);
        resident_table_bytes_[layers] = direct ? sources.size() * sizeof(PackedVisibilityGeometry::Stream) : 0;
        direct_streams_[layers] = direct && (shared || animated || bytes >= 1024U * 1024U);
        cached = direct_streams_[layers] ? sources.size() * sizeof(PackedVisibilityGeometry::Stream) : bytes;
    }
    return *cached;
}

bool RenderScene::visibility_fits_budget(bool layers) const {
    if (visibility_geometry_ && visibility_geometry_->valid->load() && (!layers || visibility_layers_))
        return true;
    auto const bytes = visibility_bytes(layers);
    // Direct streams reference resident geometry. Their address table
    // uses Device::upload, so there is no new local atlas to admit.
    if (direct_streams_[layers] || !bytes || bytes > UINT32_MAX)
        return true;
    if (previous_visibility_ && previous_visibility_.use_count() == 1 && previous_visibility_->valid->load() &&
        previous_visibility_->buffer->GetDesc().Width >= bytes)
        return true;
    if (graphics::plan_admission(graphics_.video_memory_budget(), graphics_.optional_growth_limit(), {bytes}).growth)
        return true;
    if (!resident_table_bytes_[layers])
        return false;
    direct_streams_[layers] = true;
    visibility_bytes_[layers] = resident_table_bytes_[layers];
    return true;
}

std::shared_ptr<RenderVisibilityGeometry const>
RenderScene::bind_geometry_streams(std::span<std::shared_ptr<assets::MeshAsset const> const> sources, VisibilityUpload& upload) {
    std::vector<PackedVisibilityGeometry::Stream> streams;
    streams.reserve(sources.size());
    unsigned                                      next = material_texture_srv + MaterialTextures::slot_count;
    std::unordered_map<ID3D12Resource*, unsigned> slots;
    auto                                          bind = [&](ID3D12Resource* resource) {
        auto [it, inserted] = slots.try_emplace(resource, next);
        if (!inserted)
            return it->second;
        if (slots.size() > geometry_descriptor_count)
            throw std::logic_error("Resident geometry exceeded admitted descriptors.");
        auto const                            slot = next++;
        D3D12_SHADER_RESOURCE_VIEW_DESC const view{.Format = DXGI_FORMAT_R32_TYPELESS,
                                                   .ViewDimension = D3D12_SRV_DIMENSION_BUFFER,
                                                   .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
                                                   .Buffer = {.FirstElement = 0U,
                                                              .NumElements = static_cast<unsigned>(resource->GetDesc().Width / 4U),
                                                              .StructureByteStride = 0U,
                                                              .Flags = D3D12_BUFFER_SRV_FLAG_RAW}};
        graphics_.native().CreateShaderResourceView(resource, &view, srvs_.cpu(slot));
        return slot;
    };
    for (auto const& source : sources) {
        auto const& mesh = *meshes_.at(source.get());
        auto const  stride = mesh.vertex_view.StrideInBytes;
        auto const  vertex = static_cast<unsigned>(mesh.vertex_view.BufferLocation - mesh.vertices->GetGPUVirtualAddress()) +
                             static_cast<unsigned>(mesh.base_vertex) * stride;
        auto const  index =
            static_cast<unsigned>(mesh.index_view.BufferLocation - mesh.indices->GetGPUVirtualAddress()) + mesh.first_index * 4U;
        auto const vertices = bind(mesh.vertices.Get());
        auto const indices = mesh.vertices == mesh.indices ? vertices : bind(mesh.indices.Get());
        unsigned   offset = vertex + static_cast<unsigned>(source->vertices.size()) * stride;
        unsigned   previous = 0;
        if (source->deformation_active && source->previous_pose_valid) {
            if (!mesh.previous_vertices || stride != sizeof(assets::MeshVertex) ||
                mesh.previous_vertex_view.StrideInBytes != sizeof(XMFLOAT3))
                throw std::logic_error("Invalid resident deformation history.");
            offset = static_cast<unsigned>(mesh.previous_vertex_view.BufferLocation - mesh.previous_vertices->GetGPUVirtualAddress());
            previous = bind(mesh.previous_vertices.Get());
        }
        streams.push_back(
            {vertex, index, static_cast<unsigned>(source->indices.size() / 3U), stride | 0x80000000U, vertices, indices, offset, previous});
    }
    auto atlas = std::make_shared<PackedVisibilityGeometry const>(sources, std::span(streams));
    auto buffer = graphics_.upload(atlas->headers());
    upload = {sources.size(), 0, atlas->size(), false, static_cast<unsigned>(slots.size())};
    return std::make_shared<RenderVisibilityGeometry const>(
        RenderVisibilityGeometry{.atlas = std::move(atlas), .buffer = std::move(buffer)});
}

void RenderScene::admit_detail_commands(unsigned limit) {
    if (culling_.detail_limit() == limit)
        return;
    DetailAdmission       admission{.limit = limit};
    std::vector<unsigned> unavailable;
    if (limit != ~0U) {
        // Page and forest roots always remain admissible. Only independently
        // addressable local leaves compete, once per physical command in
        // publication order. Sibling closure happens during GPU traversal.
        for (auto const& batch : batches_) {
            auto const& row = instances_[batch.first];
            if (!batch.cluster_bounds || row.page_residency != scene::PageResidency::Detail)
                continue;
            auto const& clusters = row.mesh_clusters->clusters;
            for (unsigned i = 0; i < batch.command_count; ++i) {
                auto const& cluster = clusters[i];
                if (cluster.parent == ~0U || cluster.refine_below_w != 0.F)
                    continue;
                if (admission.admitted < limit)
                    ++admission.admitted;
                else {
                    ++admission.rejected;
                    unavailable.push_back(batch.first_command + i);
                }
            }
        }
    }
    culling_.update_missing_groups(unavailable, admission);
}

void RenderScene::prepare_visibility(ID3D12GraphicsCommandList& list, VisibilityUpload& upload, bool layers) {
    // Publication invalidates the atlas whenever the mesh source set changes.
    if (visibility_geometry_ && visibility_geometry_->valid->load() && (!layers || visibility_layers_)) {
        upload.resident_views = resident_views_;
        return;
    }
    auto const sources = visibility_sources(layers);
    if (visibility_geometry_) {
        ID3D12Resource* retired[]{visibility_geometry_->buffer.Get()};
        graphics_.defer_release(retired);
        invalidate_visibility(false);
        ++surface_revision_;
    }
    if (sources.empty()) {
        return;
    }
    static_cast<void>(visibility_bytes(layers));
    if (direct_streams_[layers])
        previous_visibility_.reset();
    auto next =
        direct_streams_[layers]
            ? bind_geometry_streams(sources, upload)
            : resources_.visibility_geometry(list, sources, std::move(previous_visibility_),
                                             std::ranges::any_of(instances_, [](auto const& row) { return row.mesh_page != 0; }), &upload);
    D3D12_SHADER_RESOURCE_VIEW_DESC const view{.Format = DXGI_FORMAT_R32_TYPELESS,
                                               .ViewDimension = D3D12_SRV_DIMENSION_BUFFER,
                                               .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
                                               .Buffer = {.FirstElement = 0U,
                                                          .NumElements = static_cast<unsigned>(next->atlas->size() / 4U),
                                                          .StructureByteStride = 0U,
                                                          .Flags = D3D12_BUFFER_SRV_FLAG_RAW}};
    graphics_.native().CreateShaderResourceView(next->buffer.Get(), &view, srvs_.cpu(visibility_geometry_srv));
    visibility_geometry_ = std::move(next);
    visibility_layers_ = layers;
    resident_views_ = upload.resident_views;
    ++surface_revision_;
}

void RenderScene::cull(ID3D12GraphicsCommandList& list, XMFLOAT4X4 const& view_projection, FrameOptions const& options,
                       DepthPyramid const* depth, ID3D12CommandSignature* identity, XMFLOAT4X4 const* depth_projection) {
    if (instance_buffer_) {
        direct_singletons_ = !depth && options.depth_prediction == DepthPrediction::Off && !particles_;
        culling_.record(list, view_projection, options, depth, identity, depth_projection);
    }
}

std::optional<scene::EntityId> RenderScene::source_light(unsigned slot) const {
    // Match the single rotation performed by publish(), including the
    // placeholder at zero when a scene has no directional light.
    auto const sun = std::ranges::find(source_lights_, scene::LightKind::Directional, &scene::EvaluatedLight::kind);
    if (!slot) {
        return sun == source_lights_.end() ? std::nullopt : std::optional{sun->entity};
    }
    auto const index = slot <= std::size_t(sun - source_lights_.begin()) ? slot - 1U : slot;
    if (index >= source_lights_.size()) {
        return std::nullopt;
    }
    return source_lights_[index].entity;
}

ShadowReceiverResult RenderScene::explain_receiver(ShadowPublication publication, std::uint64_t frame_id,
                                                   ShadowReceiverSample const& sample) const {
    auto const participant = [&](unsigned index) {
        auto const& row = instances_.at(index);
        return ShadowParticipant{row.id, row.primitive, row.mesh_page, row.static_mesh_lod};
    };
    ShadowReceiverResult result{
        .publication = publication, .frame_id = frame_id, .light_entity = source_light(sample.request.light).value(), .sample = sample};
    bool const ray = (sample.flags & RayIssued) != 0;
    result.complete_geometry = complete_shadow_depth() && std::ranges::none_of(instances_, [ray](auto const& row) {
                                   return (ray ? row.readers.rays && row.casts_shadows : row.map_caster()) && has_proxy_triangles(row);
                               });
    if (sample.receiver_count == 0) {
        return result;
    }
    if (sample.receiver_count > 1 || sample.path_count > 1) {
        result.source = ReceiverSource::Ambiguous;
        return result;
    }
    result.receiver = participant(sample.receiver_row);
    if (sample.selection == ReceiverSelection::Suppressed) {
        result.source = ReceiverSource::Suppressed;
        return result;
    }
    if (sample.selection != ReceiverSelection::Evaluated) {
        result.source = ReceiverSource::Inactive;
        return result;
    }
    bool const map = (sample.flags & MapCovered) != 0;
    if (ray && map) {
        result.source = ReceiverSource::Ambiguous;
        return result;
    }
    result.source = ray ? ReceiverSource::Ray : map ? ReceiverSource::Map : ReceiverSource::Uncovered;
    if (ray) {
        result.ray_result = result.complete_geometry ? ReceiverOcclusion::Clear : ReceiverOcclusion::Incomplete;
        if ((sample.flags & RayBlocked) != 0) {
            // A GPU any-hit identifies one contributing row, never the closest.
            // A proxy hit cannot certify a blocker in the authored source.
            result.ray_result = ReceiverOcclusion::Incomplete;
            if (!has_proxy_triangles(instances_.at(sample.caster_row))) {
                result.caster = participant(sample.caster_row);
                result.ray_result = ReceiverOcclusion::Blocked;
            }
        }
    }
    return result;
}

SourceProjection SourceProjectionView::project(GeometryPublication expected, scene::EvaluatedSurfaceKey surface, XMFLOAT3 start,
                                               XMFLOAT3 end) const {
    using Status = ProjectionStatus;
    RayQuery ray{.origin = start, .direction = {}, .maximum = 1.F};
    XMStoreFloat3(&ray.direction, XMLoadFloat3(&end) - XMLoadFloat3(&start));
    auto const finite = [](XMFLOAT3 p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); };
    if (!finite(start) || !finite(end) || !finite(ray.direction) || (ray.direction.x == 0 && ray.direction.y == 0 && ray.direction.z == 0))
        return {Status::Invalid};
    if (!publication.scene_revision || !acceleration || acceleration->instances().size() != sections.size())
        return {Status::Unavailable};
    if (expected != publication)
        return {Status::Stale};
    surface = logical_surface(surface);
    auto const matches = [&](SceneInstance const& row) { return row.readers.rays && logical_surface(row.surface_key()) == surface; };
    // A partial representation cannot rule out a second intersection.
    bool found = false;
    for (std::size_t i = 0; i < sections.size(); ++i) {
        auto const& row = sections[i];
        if (!matches(row))
            continue;
        if (!row.mesh || !acceleration->has_blas(i) || has_proxy_triangles(row) || row.material.displacement_steps > 0)
            return {Status::Incomplete};
        found = true;
    }
    if (!found)
        return {Status::Unavailable};
    SourceProjection result{Status::Miss};
    bool const       stopped = acceleration->trace_any(ray, [&](RayHit const& hit) {
        auto const& row = sections[hit.instance];
        if (!matches(row))
            return false;
        auto const source_triangle = triangle_correspondence(row, acceleration->triangle(hit).source_triangle).source_triangle;
        if (!source_triangle) {
            result = {Status::Incomplete};
            return true;
        }
        if (result.status == Status::Unique)
            return true;
        result = {Status::Unique, *source_triangle, hit.barycentrics};
        XMStoreFloat3(&result.position_m, XMLoadFloat3(&start) + XMLoadFloat3(&ray.direction) * hit.distance);
        return false;
    });
    if (stopped && result.status == Status::Unique)
        return {Status::Ambiguous};
    return result;
}

ShadowSegmentResult ShadowSegmentView::trace(XMFLOAT3 receiver_m, XMFLOAT3 emitter_m, std::optional<ShadowPublication> expected) const {
    using Status = ShadowSegmentStatus;
    // Keep t in [0,1] so the endpoint remains finite under nonuniform instance scale.
    RayQuery ray{.origin = receiver_m, .direction = {}, .maximum = 1.F};
    XMStoreFloat3(&ray.direction, XMLoadFloat3(&emitter_m) - XMLoadFloat3(&receiver_m));
    auto const finite = [](XMFLOAT3 p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); };
    if (!finite(receiver_m) || !finite(emitter_m) || !finite(ray.direction) ||
        (ray.direction.x == 0 && ray.direction.y == 0 && ray.direction.z == 0)) {
        return {.status = Status::InvalidSegment, .publication = publication};
    }
    if (publication.scene_revision == 0) {
        return {.status = Status::Unprepared, .publication = publication};
    }
    if (expected && *expected != publication) {
        return {.status = Status::Stale, .publication = publication};
    }
    if (!acceleration || acceleration->instances().size() != sections.size()) {
        return {.status = Status::Unavailable, .publication = publication};
    }
    auto const participates = [](SceneInstance const& section) {
        return section.readers.rays && section.casts_shadows && !section.null_interface();
    };
    ShadowSegmentResult result{.status = Status::Clear, .publication = publication};
    // Only accepted source triangles establish binary occlusion. Rejecting a
    // proxy or uncertain alpha hit must not hide another, proven blocker.
    bool const blocked = acceleration->trace_any(ray, [&](RayHit const& hit) {
        auto const& section = sections[hit.instance];
        // The shadow segment runs from receiver to light. Single-sided
        // casters therefore use the reverse of camera-ray winding.
        if (!participates(section) || !section.mesh || (sidedness(section) == 0U && hit.front_face)) {
            return false;
        }
        auto const& triangle = acceleration->triangle(hit);
        auto const  source_triangle = triangle_correspondence(section, triangle.source_triangle).source_triangle;
        if (!source_triangle) {
            result = {.status = Status::Incomplete,
                      .publication = publication,
                      .omission = ShadowOmission::CoarseGeometry,
                      .entity = section.id,
                      .primitive = section.primitive};
            return false;
        }
        auto const& m = section.material;
        if (m.alpha_blend || m.alpha_cutoff > 0) {
            // GPU texture sampling and stochastic coverage have no exact CPU
            // counterpart. Constant cutouts and vertex alpha are deterministic.
            auto const  uv = hit.barycentrics;
            float const vertex_alpha =
                triangle.color_a.w + uv.x * (triangle.color_b.w - triangle.color_a.w) + uv.y * (triangle.color_c.w - triangle.color_a.w);
            float const alpha = std::clamp(m.opacity * vertex_alpha, 0.F, 1.F);
            if (alpha == 0.F || (!m.base_color_texture.image && alpha < m.alpha_cutoff)) {
                return false;
            }
            if (!std::isfinite(alpha) || m.base_color_texture.image || (m.alpha_blend && alpha < 1.F)) {
                result = {.status = Status::Incomplete,
                          .publication = publication,
                          .omission = ShadowOmission::AlphaCoverage,
                          .entity = section.id,
                          .primitive = section.primitive,
                          .source_triangle = source_triangle};
                return false;
            }
        }
        result = {.status = Status::Blocked,
                  .publication = publication,
                  .entity = section.id,
                  .primitive = section.primitive,
                  .source_triangle = source_triangle};
        return true;
    });
    if (blocked || result.status == Status::Incomplete) {
        return result;
    }

    auto const relevant = [&](SceneInstance const& section) {
        return participates(section) && ray.may_intersect(section.bounds.min, section.bounds.max);
    };
    for (std::size_t row = 0; row < sections.size(); ++row) {
        auto const& section = sections[row];
        bool const  proxy = has_proxy_triangles(section);
        if ((proxy || !section.mesh || !acceleration->has_blas(row)) && relevant(section)) {
            return {.status = Status::Incomplete,
                    .publication = publication,
                    .omission = proxy ? ShadowOmission::CoarseGeometry : ShadowOmission::MissingTriangles,
                    .entity = section.id,
                    .primitive = section.primitive};
        }
    }
    if (!excluded_cells.empty()) {
        if (!cell_source || !std::ranges::is_sorted(excluded_cells)) {
            return {.status = Status::Incomplete, .publication = publication, .omission = ShadowOmission::UnknownBounds};
        }
        // Streaming selects foliage with its owner, but tree canopies can
        // extend far outside the terrain's AABB. Test the actual section.
        for (auto const& section : scene::render_cell_sections(*cell_source)) {
            auto const owner = section.foliage_owner ? section.foliage_owner : section.id;
            if (std::ranges::binary_search(excluded_cells, owner) && relevant(section)) {
                return {.status = Status::Incomplete,
                        .publication = publication,
                        .omission = ShadowOmission::ExcludedCell,
                        .entity = section.id,
                        .primitive = section.primitive};
            }
        }
    }
    return result;
}

scene::RenderWorldSnapshot RenderScene::snapshot_for_lods(scene::Camera const& camera) const {
    return {.sections = particles_ ? std::vector<SceneInstance>{} : instances_,
            .lights = source_lights_,
            .camera = camera,
            .environment = environment_,
            .bounds = world_bounds_,
            .cell_source = cell_source_,
            .excluded_cells = excluded_cells_,
            .particle_batch = particles_ ? particles_->source : nullptr};
}

void RenderScene::upload_meshes(std::span<SceneInstance const* const> sources, RenderMeshMap& meshes) {
    if (sources.empty()) {
        return;
    }
    // Only pack new immutable triangle meshes. Reusing an existing mesh never
    // moves it, and retaining a single member pins at most one 8 MiB pool.
    // Page-managed assets already have their own admitted allocation.
    constexpr std::size_t pool_limit = 8U * 1024U * 1024U;
    auto const            eligible = [](assets::MeshAsset const& mesh) {
        return !mesh.deformation_active && mesh.topology == assets::MeshTopology::Triangles;
    };
    // Avoid fragmenting small pooled draws. Each qualifying stream saves
    // at least one default-heap allocation unit.
    auto const candidate = [&](assets::MeshAsset const& mesh) { return eligible(mesh) && mesh.vertices.size() >= 4096; };
    struct Group {
        std::size_t            first, end, upload;
        ComPtr<ID3D12Resource> retained_indices;
    };
    std::vector<Group>                        groups;
    std::vector<graphics::StaticBufferUpload> requests;
    std::vector<std::span<std::byte const>>   vertices, indices;
    // Keep borrowed span addresses stable until the synchronous staging copy.
    vertices.reserve(sources.size());
    indices.reserve(sources.size());
    for (std::size_t first = 0; first < sources.size();) {
        auto const& source = *sources[first]->mesh;
        auto const  coverage = [](SceneInstance const* row) {
            return row->mesh_clusters ? row->mesh_clusters->position_indices.get() : nullptr;
        };
        if (source.morph_pose && !coverage(sources[first])) {
            if (auto generated = resources_.morph_mesh(sources[first]->mesh, particle_shaders_)) {
                meshes.at(&source) = std::move(generated);
                ++first;
                continue;
            }
        }
        auto       buffers = mesh_uploads(source.vertices, source.indices);
        auto       bytes = buffers[0].bytes.size() + buffers[1].bytes.size();
        auto const begin = vertices.size();
        auto       end = first + 1U;
        if (auto const* stream = coverage(sources[first])) {
            if (stream->size() != source.indices.size())
                throw std::invalid_argument("Coverage must preserve every triangle corner.");
            for (size_t corner = 0; corner < stream->size(); ++corner) {
                unsigned const index = (*stream)[corner];
                using PositionBits = std::array<unsigned, 3>;
                if (index >= source.vertices.size() || std::bit_cast<PositionBits>(source.vertices[index].position) !=
                                                           std::bit_cast<PositionBits>(source.vertices[source.indices[corner]].position))
                    throw std::invalid_argument("Coverage index changes the source position.");
            }
            indices.push_back(std::as_bytes(std::span(*stream)));
            buffers[1].additional = std::span(indices).last(1);
        } else if (candidate(source) && uniform_vertex_tail(source.vertices)) {
            buffers[0].packed_size = source.vertices.size() * vertex_prefix + vertex_tail;
            buffers[0].pack = pack_uniform_vertices;
        } else if (eligible(source)) {
            while (end < sources.size() && bytes < pool_limit && !coverage(sources[end]) && eligible(*sources[end]->mesh)) {
                auto const& next = *sources[end]->mesh;
                auto const  v = std::as_bytes(std::span(next.vertices));
                auto const  i = std::as_bytes(std::span(next.indices));
                if (v.size() + i.size() > pool_limit - bytes || (candidate(next) && uniform_vertex_tail(next.vertices))) {
                    break;
                }
                vertices.push_back(v);
                indices.push_back(i);
                bytes += v.size() + i.size();
                ++end;
            }
            buffers[0].additional = std::span(vertices).subspan(begin);
            buffers[1].additional = std::span(indices).subspan(begin);
        }
        // The previous pose can still be in use by another view. Retain its
        // immutable topology while publishing independent current and motion streams.
        ComPtr<ID3D12Resource> retained;
        if (source.deformation_active && source.previous_pose_valid && !coverage(sources[first])) {
            auto prior = source.previous_pose_source.lock();
            if (prior && prior->deformation_active && prior->indices == source.indices) {
                auto mesh = resources_.find_mesh(*prior);
                if (mesh && !mesh->pooled && !mesh->detail_page && !mesh->coverage_view.SizeInBytes &&
                    mesh->index_view.BufferLocation == mesh->indices->GetGPUVirtualAddress() &&
                    mesh->index_view.SizeInBytes == buffers[1].bytes.size())
                    retained = mesh->indices;
            }
        }
        groups.push_back({first, end, requests.size(), retained});
        requests.push_back(buffers[0]);
        if (!retained)
            requests.push_back(buffers[1]);
        if (source.deformation_active && source.previous_pose_valid) {
            if (source.previous_positions.size() != source.vertices.size() ||
                !std::ranges::all_of(source.previous_positions, [](auto const& position) {
                    return std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z);
                })) {
                throw std::invalid_argument("An evaluated previous pose must contain one finite position per mesh vertex.");
            }
            requests.push_back({.bytes = std::as_bytes(std::span(source.previous_positions)),
                                .final_state = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE,
                                .name = L"Previous mesh positions"});
        }
        first = end;
    }
    if (requests.empty())
        return;
    auto const buffers = graphics::upload_fresh_buffers(graphics_, requests);
    for (auto const& group : groups) {
        unsigned first_index = 0;
        int      base_vertex = 0;
        for (auto row = group.first; row < group.end; ++row) {
            auto const& source = sources[row]->mesh;
            auto const  offset = group.upload;
            auto const  previous = source->deformation_active && source->previous_pose_valid
                                       ? buffers[offset + (group.retained_indices ? 1U : 2U)]
                                       : ComPtr<ID3D12Resource>{};
            auto const& index_buffer = group.retained_indices ? group.retained_indices : buffers[offset + 1U];
            auto        mesh = resources_.remember_mesh(source, buffers[offset], index_buffer, previous);
            if (requests[offset].pack) {
                mesh->vertex_view.StrideInBytes = vertex_prefix;
                mesh->vertex_view.SizeInBytes -= vertex_tail;
                mesh->previous_vertex_view = mesh->vertex_view;
            }
            if (sources[row]->mesh_clusters && sources[row]->mesh_clusters->position_indices) {
                mesh->index_view.SizeInBytes = static_cast<UINT>(source->indices.size() * sizeof(unsigned));
                mesh->coverage_view = mesh->index_view;
                mesh->coverage_view.BufferLocation += mesh->index_view.SizeInBytes;
            }
            if (group.end - group.first > 1U) {
                mesh->pooled = true;
                mesh->first_index = first_index;
                mesh->base_vertex = base_vertex;
                first_index += static_cast<unsigned>(source->indices.size());
                base_vertex += static_cast<int>(source->vertices.size());
            }
            meshes.at(source.get()) = std::move(mesh);
        }
    }
}

bool RenderScene::prepare_ray_meshes(std::span<SceneInstance const> sections, std::span<GeometryRow const> membership,
                                     RenderMeshMap const& meshes, bool defer_rays, SceneUploadStats& stats) {
    stats.ray_blas_pending = 0;
    std::unordered_set<assets::MeshAsset const*> seen;
    for (std::size_t i = 0; i < sections.size(); ++i) {
        auto const& instance = sections[i];
        auto const* source = instance.mesh.get();
        if (!membership[i].readers.rays || !seen.insert(source).second)
            continue;
        auto const& mesh = meshes.at(source);
        if (source->deformation_active || source->topology != assets::MeshTopology::Triangles) {
            continue;
        }
        auto& build = mesh->ray_build(ray_build_.build);
        if (!build.blas && !build.pending)
            build.blas = resources_.find_rigid_blas(*source, ray_build_.build);
        if (build.blas) {
            continue;
        }
        if (build.pending && (!defer_rays || build.pending->ready())) {
            // A failed job propagates its exception to the requesting view.
            // Clear the ticket first so retrying the publication can succeed.
            auto completed = std::move(build.pending);
            build.blas = completed->result.get();
            ++stats.ray_blas_builds;
            ++stats.ray_blas_background;
        } else if (defer_rays) {
            if (!build.pending) {
                build.pending = resources_.ray_build_queue().submit(mesh->source, ray_build_.build);
            }
            // Backpressure also counts as pending. Never publish partial ray coverage.
            ++stats.ray_blas_pending;
        }
    }
    return stats.ray_blas_pending == 0;
}

std::vector<RayInstanceInput> RenderScene::ray_placements(std::span<SceneInstance const> sections, std::span<GeometryRow const> membership,
                                                          RenderMeshMap const& meshes, SceneUploadStats& stats) {
    std::vector<RayInstanceInput> placements;
    placements.reserve(sections.size());
    for (std::size_t i = 0; i < sections.size(); ++i) {
        auto const& instance = sections[i];
        if (!membership[i].readers.rays) {
            // Reserve the material/instance slot but never insert a duplicate
            // page in the TLAS or build a BLAS for the raster hierarchy.
            placements.emplace_back();
            continue;
        }
        auto& mesh = *meshes.at(instance.mesh.get());
        mesh.detail_page |= instance.mesh_page != 0;
        auto&       build = mesh.ray_build(ray_build_.build);
        auto const& source = *instance.mesh;
        bool const  refit = ray_geometry_mode_ != scene::RayGeometryMode::Rebuild && source.deformation_active;
        auto&       blas = refit ? build.refitted : build.blas;
        if (!blas && source.topology == assets::MeshTopology::Triangles) {
            if (refit) {
                if (auto const previous = source.previous_pose_source.lock()) {
                    if (auto const prior = resources_.find_mesh(*previous)) {
                        auto const& cache = prior->ray_build(ray_build_.build);
                        if (auto const& base = cache.refitted ? cache.refitted : cache.blas) {
                            blas = base->try_refit(instance.mesh);
                        }
                    }
                }
            }
            if (blas) {
                ++stats.ray_blas_refits;
            } else {
                blas = build_ray_blas(instance.mesh, ray_build_.build);
                ++stats.ray_blas_builds;
            }
        }
        resources_.remember_rigid_blas(mesh.source, blas, instance.mesh_page || instance.static_mesh_lod);
        placements.push_back({.blas = blas,
                              .local_to_world = instance.transform,
                              .key = instance.id,
                              .casts_shadows = instance.casts_shadows,
                              .deformed = split_ray_geometry_ && source.deformation_active,
                              .animated = source.deformation_active,
                              .detail_page = instance.mesh_page != 0});
    }
    return placements;
}

// A unified atlas containing a new pose each tick would never finish.
// With split geometry only the stable primary atlas can be deferred.
static bool can_defer_atlas(std::span<SceneInstance const> sections, bool split) {
    return split || std::ranges::none_of(sections, [](auto const& row) { return row.mesh->deformation_active; });
}

bool RenderScene::complete_ray_builds(bool wait, SceneUploadStats& stats) {
    if (!ray_build_pending_ || !prepare_ray_meshes(instances_, records_.rows(), meshes_, !wait, stats)) {
        return false;
    }
    // Read the current instance rows at delivery, never those of the frame
    // that queued the builds. Only immutable source data crosses threads.
    auto                                      placements = ray_placements(instances_, records_.rows(), meshes_, stats);
    std::vector<graphics::StaticBufferUpload> uploads;
    auto publication = rays_.prepare(placements, instance_data_, uploads, stats, split_ray_geometry_, effective_ray_build(),
                                     !wait && can_defer_atlas(instances_, split_ray_geometry_));
    if (!publication) {
        return false;
    }
    auto                         buffers = graphics::upload_static_buffers(graphics_, uploads);
    std::vector<ID3D12Resource*> retiring;
    rays_.retiring_resources(*publication, retiring);
    graphics_.defer_release(retiring);
    rays_.publish(std::move(*publication), buffers);
    ray_build_pending_ = false;
    return true;
}

void RenderScene::invalidate_visibility(bool retain) {
    // The retiring fence retains the allocation. Reuse its ranges only
    // on this direct queue and only if no other view owns the generation.
    if (retain && !visibility_geometry_->atlas->direct())
        previous_visibility_ = std::move(visibility_geometry_);
    else
        visibility_geometry_.reset();
    D3D12_SHADER_RESOURCE_VIEW_DESC const view{
        .Format = DXGI_FORMAT_R32_TYPELESS,
        .ViewDimension = D3D12_SRV_DIMENSION_BUFFER,
        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
        .Buffer = {.FirstElement = 0U, .NumElements = 1U, .StructureByteStride = 0U, .Flags = D3D12_BUFFER_SRV_FLAG_RAW}};
    graphics_.native().CreateShaderResourceView(nullptr, &view, srvs_.cpu(visibility_geometry_srv));
}

namespace {
FrustumCulling::Publication prepare_draw_ranges(FrustumCulling& culling, std::span<SceneInstance const> sections,
                                                std::span<GeometryRow const> membership, ID3D12Resource* generated,
                                                std::vector<CullingBatch>& batches, std::vector<CullingBatch>& shadow_batches,
                                                bool animated, bool writable_bounds = false) {
    std::vector<CullingBounds>  culling_bounds;
    std::vector<CullingCommand> commands;
    visibility_commands(sections, membership, batches, culling_bounds, commands);
    auto publication = culling.prepare(culling_bounds, batches, std::move(commands), sections.size(), generated, animated, writable_bounds);
    // Direct and shadow fallbacks use only terminal groups.
    // Residency may make a coarse group terminal.
    // Shadow batches must inherit the same exact range.
    for (auto& batch : batches)
        if (batch.command_count > 1)
            batch.index_count = terminal_indices(sections[batch.first].mesh_clusters.get(), batch.index_count);
    shadow_batches = caster_batches(batches, membership);

    return publication;
}

} // namespace

FrustumCulling::Publication RenderScene::prepare_batches(std::span<SceneInstance const> sections, std::span<GeometryRow const> membership,
                                                         RenderMeshMap const& meshes, ID3D12Resource* generated,
                                                         std::vector<CullingBatch>& batches, std::vector<CullingBatch>& shadow_batches,
                                                         bool animated, SceneUploadStats& stats) {
    std::vector<std::pair<unsigned, RenderMesh const*>> deformed;
    std::size_t                                         first = 0U;
    while (first < sections.size()) {
        std::size_t end = first + 1U;
        auto const& instance = sections[first];
        while (end < sections.size() && same_mesh(instance, sections[end]) && view_layer(instance) == view_layer(sections[end])) {
            ++end;
        }
        auto const& mesh = meshes.at(instance.mesh.get());
        if (!generated && mesh->morph_bounds_address())
            deformed.emplace_back(static_cast<unsigned>(batches.size()), mesh.get());
        batches.push_back({.first = static_cast<unsigned>(first),
                           .count = static_cast<unsigned>(end - first),
                           .index_count = static_cast<unsigned>(instance.mesh->indices.size()),
                           .first_index = mesh->first_index,
                           .base_vertex = mesh->base_vertex,
                           .pool = mesh->pooled && !view_layer(instance) ? mesh->vertex_view.BufferLocation : 0U});
        first = end;
    }
    auto publication = prepare_draw_ranges(culling_, sections, membership, generated, batches, shadow_batches, animated, !deformed.empty());
    if (!publication.bounds || deformed.empty())
        return publication;
    // Hierarchical blocks need matching parent reductions. Keep their entire
    // cut on the evaluated CPU bounds until the GPU also builds the parents.
    auto const& layout = publication.layout;
    std::erase_if(deformed, [&](auto const& entry) {
        auto const& batch = batches[entry.first];
        return batch.cluster_bounds || batch.command_count != 1 || batch.count >= 128 ||
               (batch.block_count && layout.blocks[batch.first_block].row_count >= 128);
    });
    if (deformed.empty())
        return publication;
    std::vector<ID3D12Resource*> references{publication.bounds.Get()};
    for (auto const& entry : deformed)
        references.push_back(entry.second->vertices.Get());
    graphics_.retain_upload_targets(references);
    auto& list = graphics_.begin();
    auto& target = *publication.bounds.Get();
    Device::transition(list, target, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    for (auto const& [index, mesh] : deformed) {
        auto const& batch = batches[index];
        auto const  offset = layout.commands[batch.first_command].first;
        for (unsigned j = 0; j < batch.count; ++j) {
            resources_.record_morph_bounds(list, *mesh, sections[batch.first + j].transform, target, offset + j);
            ++stats.gpu_deformed_bounds;
        }
    }
    Device::transition(list, target, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    graphics_.submit(false);
    return publication;
}

std::optional<ScenePublication> RenderScene::replace_pages(std::span<MeshChoice const> previous, std::span<MeshChoice const> current,
                                                           ShadowSystem& shadow_system, float near_distance) {
    if (previous.size() != current.size() || particles_ || ray_build_pending_)
        return std::nullopt;

    // Camera pages have empty ray placements and no emitter entries. A
    // one-for-one change leaves the pinned source and its material slot live.
    bool const retained_consumers = path_data_ || mesh_light_count_ || rays_.prepared_acceleration();

    // Page sets are immutable. Repeated instances share the same old and new
    // mesh addresses. Require a one-to-one substitution to preserve row order.
    std::unordered_map<assets::MeshAsset const*, MeshPageDraw const*> replacements;
    std::size_t                                                       expected = 0;
    for (std::size_t i = 0; i < previous.size(); ++i) {
        auto const& a = previous[i];
        auto const& b = current[i];
        if (a == b)
            continue;
        if (!a.pages || !b.pages || a.source != b.source || a.key != b.key || a.terrain != b.terrain || a.cuts != b.cuts ||
            (retained_consumers && !a.retains_source()) || a.pages->size() != b.pages->size())
            return std::nullopt;
        for (std::size_t j = 0; j < a.pages->size(); ++j) {
            auto const& old = a.pages->at(j);
            auto const& next = b.pages->at(j);
            if (old == next)
                continue;
            if (!next->resource || !next->generation || next->generation != next->resource->page_generation ||
                next->resource->source != next->mesh)
                throw std::logic_error("Stale page substitution.");
            if ((old->mesh != next->mesh && meshes_.contains(next->mesh.get())) || old->mesh->shading != next->mesh->shading ||
                replacements.try_emplace(old->mesh.get(), next.get()).first->second != next.get())
                return std::nullopt;
            ++expected;
        }
    }
    if (!expected)
        return std::nullopt;
    if (retained_consumers) {
        for (auto const& [source, replacement] : replacements) {
            auto const found = page_placements_.find(source);
            if (found == page_placements_.end())
                return std::nullopt;
            for (auto range : found->second)
                for (auto const& row : std::span(instances_).subspan(range.first, range.count))
                    if (row.readers.rays || !row.readers.camera || row.map_caster() || row.mesh.get() != source)
                        return std::nullopt;
        }
    }
    // A lens or error change can leave every physical page intact.
    // Replace only the command thresholds. No vertex/index bindings,
    // instance runs, culling bounds or visibility headers have changed.
    if (std::ranges::all_of(replacements, [](auto const& pair) { return pair.first == pair.second->mesh.get(); })) {
        std::vector<FrustumCulling::ThresholdUpdate> updates;
        std::size_t                                  matched = 0;
        for (auto const& [source, page] : replacements) {
            auto const found = page_placements_.find(source);
            if (found == page_placements_.end() || !page->clusters || meshes_.at(source) != page->resource)
                return std::nullopt;
            for (auto range : found->second) {
                auto const batch = std::ranges::lower_bound(batches_, range.first, {}, &CullingBatch::first);
                if (batch == batches_.end() || batch->first != range.first || batch->count != range.count)
                    return std::nullopt;
                matched += range.count;
                // Single-command terminal fallback has no refinement.
                if (batch->command_count == 1)
                    continue;
                if (batch->command_count != page->clusters->clusters.size())
                    return std::nullopt;
                for (unsigned j = 0; j < batch->command_count; ++j) {
                    auto const threshold = page->clusters->clusters[j].refine_below_w;
                    if (threshold > 0)
                        updates.push_back({batch->first_command + j, threshold});
                }
            }
        }
        if (matched != expected)
            return std::nullopt;
        culling_.update_thresholds(updates);
        for (auto const& [source, page] : replacements)
            for (auto range : page_placements_.at(source))
                for (auto& row : std::span(instances_).subspan(range.first, range.count))
                    row.mesh_clusters = page->clusters;
        return ScenePublication{
            .stats = {.meshes_in_use = static_cast<unsigned>(meshes_.size())}, .radiance_changed = true, .temporal_changed = true};
    }
    // Mixed topology and metadata changes still need a full publication.
    if (std::ranges::any_of(replacements, [](auto const& pair) { return pair.first == pair.second->mesh.get(); }))
        return std::nullopt;
    resources_.prune();
    RenderMeshMap staged;
    staged.reserve(replacements.size());
    std::vector<ID3D12Resource*> retiring;
    for (auto [source, next] : replacements) {
        auto const it = meshes_.find(source);
        if (it == meshes_.end() || it->second->pooled || it->second->indices != it->second->vertices ||
            !staged.emplace(next->mesh.get(), next->resource).second)
            return std::nullopt;
        retiring.push_back(it->second->vertices.Get());
    }

    // Stage only changed rows. No material, transform, texture, light or
    // caster role can change. A shadowless view may still replace geometry
    // tagged for casting, so publish its footprints for future shadow views.
    std::vector<std::pair<SceneInstance*, SceneInstance>> edits;
    edits.reserve(expected);
    scene::WorldChanges changes;
    for (auto const& [source, replacement] : replacements) {
        auto const found = page_placements_.find(source);
        if (found == page_placements_.end())
            return std::nullopt;
        for (auto const range : found->second) {
            auto const first_edit = edits.size();
            for (auto& row : std::span(instances_).subspan(range.first, range.count)) {
                if (row.mesh.get() != source || !row.mesh_page || !row.readers.camera || view_layer(row))
                    return std::nullopt;
                auto& next = edits.emplace_back(&row, row).second;
                replacement->apply_to(next);
                // New position-only indices can split an opaque/masked run.
                if (!same_mesh(edits[first_edit].second, next))
                    return std::nullopt;
                auto const delta = scene::compare_world_sections(std::span(&row, 1), std::span(&next, 1));
                if (delta.membership)
                    return std::nullopt;
                changes.casters |= delta.casters;
                changes.geometry |= delta.geometry;
                changes.mesh_or_pose |= delta.mesh_or_pose;
                if (delta.unknown_bounds || changes.count + delta.count > changes.capacity) {
                    changes.unknown_bounds = true;
                    changes.count = 0;
                }
                if (!changes.unknown_bounds) {
                    std::copy_n(delta.footprints.begin(), delta.count, changes.footprints.begin() + changes.count);
                    changes.count += delta.count;
                }
            }
        }
    }
    if (edits.size() != expected)
        return std::nullopt;
    // Avoid a second full instance walk and rebuilding every map node.
    // The old table must cover each unique row. Unfinished revisions and
    // duplicate or anonymous surface keys use the full history path.
    std::vector<std::size_t> changed_rows;
    if (previous_surface_revision_ == surface_revision_ && previous_surfaces_.size() == instances_.size()) {
        changed_rows.reserve(edits.size());
        for (auto const& edit : edits)
            changed_rows.push_back(static_cast<std::size_t>(edit.first - instances_.data()));
    }
    std::vector<CullingBatch>                  batches, shadows;
    std::optional<FrustumCulling::Publication> prepared;
    static_assert(std::is_nothrow_swappable_v<SceneInstance>);
    auto exchange = [&] {
        for (auto& [row, next] : edits)
            std::swap(*row, next);
    };
    exchange();
    try {
        // One-to-one replacements preserve instance runs. Start from full
        // index counts because the previous cut may have used a terminal prefix.
        batches.reserve(batches_.size());
        for (auto const& old : batches_) {
            auto const&  instance = instances_[old.first];
            CullingBatch batch{.first = old.first,
                               .count = old.count,
                               .index_count = static_cast<unsigned>(instance.mesh->indices.size()),
                               .first_index = old.first_index,
                               .base_vertex = old.base_vertex,
                               .pool = old.pool};
            if (auto it = staged.find(instance.mesh.get()); it != staged.end()) {
                auto const& mesh = *it->second;
                batch.first_index = mesh.first_index;
                batch.base_vertex = mesh.base_vertex;
                batch.pool = mesh.pooled ? mesh.vertex_view.BufferLocation : 0U;
            }
            batches.push_back(batch);
        }
        prepared = prepare_draw_ranges(culling_, instances_, records_.rows(), nullptr, batches, shadows, animation_layout_ != nullptr);
        auto const buffers = culling_.retired_resources(*prepared);
        retiring.insert(retiring.end(), buffers.begin(), buffers.end());
        if (visibility_geometry_)
            retiring.push_back(visibility_geometry_->buffer.Get());
        graphics_.defer_release(retiring);
    } catch (...) {
        exchange();
        throw;
    }
    if (visibility_geometry_)
        invalidate_visibility(true);
    culling_.publish(std::move(*prepared));
    // Each replaced page has one payload even if many placements use it.
    for (std::size_t i = 0; i < visibility_bytes_.size(); ++i) {
        auto& cached = visibility_bytes_[i];
        if (!cached || direct_streams_[i])
            continue;
        for (auto const& [old, page] : replacements) {
            *cached -= PackedVisibilityGeometry::required_bytes(*old);
            *cached += PackedVisibilityGeometry::required_bytes(*page->mesh);
        }
    }
    batches_ = std::move(batches);
    shadow_batches_ = std::move(shadows);
    // All targets are distinct and absent from the old mesh table. No
    // ranges move and reinsertion cannot grow the original table.
    for (auto const& [source, replacement] : replacements) {
        auto mesh = meshes_.extract(source);
        mesh.key() = replacement->mesh.get();
        mesh.mapped() = replacement->resource;
        meshes_.insert(std::move(mesh));
        auto node = page_placements_.extract(source);
        node.key() = replacement->mesh.get();
        page_placements_.insert(std::move(node));
    }
    pending_surface_rows_ = std::move(changed_rows);
    for (auto& [row, old] : edits)
        previous_surfaces_.erase(row->surface_key());
    ++surface_revision_;
    publish_changes(changes, shadow_system, near_distance, false, {});
    return ScenePublication{
        .stats = {.meshes_in_use = static_cast<unsigned>(meshes_.size())}, .radiance_changed = true, .temporal_changed = true};
}

namespace {
// Publication runs exclusively on the render thread. Stage changed rows
// in the contiguous resident table so existing consumers can still read a
// full span. The incoming vector owns their predecessors until commit.
struct PoseTransaction {
    std::span<SceneInstance>  resident, edits;
    std::span<unsigned const> indices;
    bool                      staged = false;
    void exchange() noexcept {
        static_assert(std::is_nothrow_swappable_v<SceneInstance>);
        for (std::size_t n = 0; n < indices.size(); ++n)
            std::swap(resident[indices[n]], edits[n]);
    }
    ~PoseTransaction() {
        if (staged)
            exchange();
    }
};
}

ScenePublication RenderScene::publish(scene::RenderWorldSnapshot world, bool ray_queries, ShadowSystem& shadows, bool defer_rays,
                                      unsigned stream_cpu_mib, MeshLodSelection* stable_selection) {
    resources_.prune();
    auto                                         particle_status = stage_particles(graphics_, world, ray_queries);
    std::shared_ptr<ParticleInstances const>     generated;
    std::optional<MaterialTextures::Publication> pending_textures;
    auto                                         surfaces = particle_surfaces_;
    if (world.particle_batch) {
        // Secure actual allocations before committing to GPU placement.
        // Partial reservations are private and can be dropped on a miss.
        auto reserve = [&] {
            auto remaining = graphics_.optional_growth_limit();
            auto count = world.particle_batch->count;
            for (auto& surface : surfaces) {
                if (surface && surface->GetDesc().Width >= count * sizeof(GpuSurfaceInstance))
                    continue;
                auto desc = graphics::buffer_description(std::bit_ceil(count) * sizeof(GpuSurfaceInstance),
                                                         D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
                surface = graphics::create_optional_resource(graphics_, desc, D3D12_RESOURCE_STATE_COMMON, L"Particle surface history",
                                                             graphics::MemorySubsystem::Scene, nullptr, nullptr, &remaining);
                if (!surface)
                    return false;
            }
            MaterialTextures::validate_bindings(world.sections);
            pending_textures.emplace(material_textures_.prepare(world.sections, stream_cpu_mib));
            auto const prototype = gpu_instance(world.sections.front(), *pending_textures, 0U);
            generated =
                resources_.particle_builder(particle_shaders_).generate(world.particle_batch, prototype, particle_status, &remaining, true);
            return bool(generated);
        };
        if (!reserve()) {
            pending_textures.reset();
            surfaces = {};
            particle_status = {.route = ParticleRoute::CpuBudget, .count = world.particle_batch->count};
            world.sections.clear();
            scene::materialize_particles(world);
        }
    }
    bool const          particle_change = world.particle_batch != (particles_ ? particles_->source : nullptr);
    auto const*         stable_layout = stable_selection ? stable_selection->layout.get() : nullptr;
    bool const          compact_pose = stable_selection && stable_selection->status.pose_reused;
    PoseTransaction     transaction{instances_, world.sections, {}};
    scene::WorldChanges pose_changes;
    if (compact_pose) {
        if (!stable_layout || !world.animation_layout || world.animation_layout != animation_layout_ || generated || particles_ ||
            stable_layout->destinations.size() != instances_.size() || stable_layout->dynamic_rows.size() != world.sections.size())
            throw std::logic_error("Pose publication does not match the resident scene.");
        transaction.indices = stable_layout->dynamic_rows;
        if (std::ranges::adjacent_find(transaction.indices, std::greater_equal<>{}) != transaction.indices.end())
            throw std::logic_error("Pose destinations must be strictly increasing.");
        std::vector<SceneInstance> before;
        before.reserve(transaction.indices.size());
        for (auto index : transaction.indices)
            before.push_back(instances_.at(index));
        pose_changes = scene::compare_world_sections(before, world.sections);
        transaction.exchange();
        transaction.staged = true;
    }
    auto&      sections = compact_pose ? instances_ : world.sections;
    auto const old_row = [&](std::size_t n, unsigned i) -> SceneInstance const& {
        return compact_pose ? world.sections[n] : instances_[i];
    };
    if (sections.size() > std::numeric_limits<UINT>::max() / sizeof(InstanceData)) {
        throw std::length_error("The scene exceeds the D3D12 instance view limit.");
    }
    // A nonzero source row identifies an immutable section within a layout.
    // Page expansion may duplicate or reorder rows, and LODs may replace a mesh.
    bool const            streaming = stream_cpu_mib != 0;
    bool                  reuse = world.animation_layout && world.animation_layout == animation_layout_ && !generated && !particles_ &&
                                  sections.size() == instances_.size() && streaming == material_textures_.current().streaming;
    bool                  stable_rows = reuse || compact_pose;
    std::vector<unsigned> refreshed;
    if (stable_rows && stable_layout) {
        // The source layout guarantees unchanged static sections. The
        // renderer has also verified the cut, roles and grouping policy.
        refreshed = stable_layout->dynamic_rows;
        for (std::size_t n = 0; n < refreshed.size(); ++n) {
            auto const  i = refreshed[n];
            auto const& row = sections[i];
            MaterialTextures::validate_bindings(std::span(&row, 1));
            reuse &= MaterialTextures::same_bindings(row.material, old_row(n, i).material);
        }
    } else if (stable_rows) {
        for (unsigned i = 0; i < sections.size(); ++i) {
            auto const& row = sections[i];
            auto const& old = instances_[i];
            if (row.animation_source_row != old.animation_source_row) {
                stable_rows = reuse = false;
                break;
            }
            if (row.animation_source_row && row.surface_key() == old.surface_key() && same_mesh(row, old) && row.readers == old.readers &&
                row.casts_shadows == old.casts_shadows)
                continue;
            MaterialTextures::validate_bindings(std::span(&row, 1));
            reuse &= MaterialTextures::same_bindings(row.material, old.material);
            refreshed.push_back(i);
        }
    }
    if (!stable_rows)
        MaterialTextures::validate_bindings(sections);
    auto lights = build_lights(world);
    // The strongest celestial body heads the directional list when present.
    // Other directional lights retain their authored order and local maps.
    auto const primary_directional = std::ranges::find(lights, 0U, &AnalyticLight::kind);
    if (primary_directional == lights.end()) {
        lights.insert(lights.begin(), AnalyticLight{.direction = {0, 1, 0}});
    } else {
        std::rotate(lights.begin(), primary_directional, primary_directional + 1);
    }
    auto pending_environment = std::move(world.environment);
    scene::validate_environment(
        {.strength = pending_environment.strength, .yaw_degrees = pending_environment.yaw_degrees, .texture = pending_environment.texture});
    if (pending_environment.sky.has_value() != pending_environment.celestial.has_value())
        throw std::invalid_argument("A procedural atmosphere and its celestial state must be published together.");
    bool const environment_changed = environment_ != pending_environment;
    bool const environment_source_changed =
        environment_.sky.has_value() != pending_environment.sky.has_value() || environment_.texture != pending_environment.texture ||
        environment_.encoded != pending_environment.encoded || environment_.image_based != pending_environment.image_based;
    std::shared_ptr<RenderEnvironment const> next_environment;
    if (pending_environment.texture && !pending_environment.sky && pending_environment.encoded == nullptr) {
        throw std::invalid_argument("Resolve the native environment texture before publishing the scene.");
    }
    if (environment_source_changed && !pending_environment.sky && pending_environment.encoded) {
        next_environment = resources_.environment(pending_environment.encoded, pending_environment.image_based);
    }
    lights.front().shadow_slice = no_local_shadow_slice; // The first directional has dedicated cascades.
    auto       local_shadow_views = plan_local_shadow_matrices(std::span(lights).subspan(1), shadows.layer_budget(), &world.bounds);
    auto&      local_shadows = shadows.local_maps();
    bool const local_views_changed =
        !std::ranges::equal(std::as_bytes(std::span(local_shadow_views)), std::as_bytes(local_shadows.matrices()));
    std::optional<LocalShadowMaps> pending_atlas;
    if (local_shadow_views.size() != local_shadows.matrices().size()) {
        pending_atlas.emplace(graphics_, std::move(local_shadow_views));
        // A resident atlas needs a ready replacement before we commit the new light layout.
        // When no map has been allocated, the first raster consumer still prepares it lazily.
        if (local_shadows.layers()) {
            pending_atlas->prepare();
        }
    }
    auto const       light_bytes = std::as_bytes(std::span(lights));
    auto const       current_light_bytes = std::as_bytes(std::span(lights_));
    bool const       lights_changed = local_views_changed || !std::ranges::equal(light_bytes, current_light_bytes);
    auto const       light_tree = lights_changed ? build_light_tree(lights) : std::vector<LightTreeNode>{};
    SceneUploadStats stats;
    // Stable slots retain the actual resident resources. A changed mesh
    // on any dynamic row requires staging a new table before publication.
    auto const same_sections = [&](auto same) {
        if (!stable_rows)
            return std::ranges::equal(instances_, sections, same);
        for (std::size_t n = 0; n < refreshed.size(); ++n) {
            auto i = refreshed[n];
            if (!same(old_row(n, i), sections[i]))
                return false;
        }
        return true;
    };
    auto const needs_streams = [](SceneInstance const& row) {
        return row.readers.camera || row.map_caster() || row.mesh->deformation_active;
    };
    bool const retain_meshes =
        same_sections([&](auto const& a, auto const& b) { return a.mesh == b.mesh && needs_streams(a) == needs_streams(b); });
    RenderMeshMap                     staged_meshes;
    auto&                             new_meshes = retain_meshes ? meshes_ : staged_meshes;
    std::vector<SceneInstance const*> new_mesh_sources;
    if (!retain_meshes) {
        for (auto const& instance : sections) {
            auto const* source = instance.mesh.get();
            if (source == nullptr || source->vertices.empty() || source->indices.empty()) {
                throw std::invalid_argument("An evaluated mesh section requires indexed geometry.");
            }
            bool const streams = needs_streams(instance);
            if (auto it = new_meshes.find(source); it != new_meshes.end()) {
                // A later placement can promote a ray-only source to raster.
                if (!streams || !it->second || it->second->vertices)
                    continue;
                new_meshes.erase(it);
            }
            if (!streams) {
                // Rigid ray builds read the immutable source and own a separate
                // traversal layout. Never register a streamless mesh as drawable.
                auto const prior = meshes_.find(source);
                if (prior != meshes_.end() && !prior->second->vertices) {
                    new_meshes.emplace(source, prior->second);
                    continue;
                }
            } else if (auto shared = resources_.find_mesh(*source)) {
                static_cast<void>(new_meshes.emplace(source, std::move(shared)));
                continue;
            }
            auto const primitive_size = assets::vertices_per_primitive(source->topology);
            if (primitive_size == 0 || source->indices.size() % primitive_size != 0U ||
                std::ranges::any_of(source->indices, [&](auto index) { return index >= source->vertices.size(); })) {
                throw std::invalid_argument("An evaluated mesh section has invalid topology or primitive indices.");
            }
            if (!streams) {
                auto mesh = std::make_shared<RenderMesh>();
                mesh->source = instance.mesh;
                new_meshes.emplace(source, std::move(mesh));
                continue;
            }
            static_cast<void>(new_meshes.try_emplace(source));
            new_mesh_sources.push_back(&instance);
        }
        upload_meshes(new_mesh_sources, new_meshes);
    }
    // Replacing a resource for the same source can change its suballocation
    // without changing the authored geometry or invalidating temporal data.
    bool const bindings_changed = !retain_meshes && new_meshes != meshes_;
    // The layout check above includes page, role and mesh substitutions.
    // All remaining comparisons can skip immutable source rows.
    auto const rows_equal = [&](auto const& before, auto const& after, auto same) {
        if (!stable_rows)
            return std::ranges::equal(before, after, same);
        return std::ranges::all_of(refreshed, [&](unsigned i) { return same(before[i], after[i]); });
    };
    bool const roles_changed = !same_sections(
        [](auto const& a, auto const& b) { return a.readers.camera == b.readers.camera && a.readers.rays == b.readers.rays; });
    // Compare the sources actually used for reconstruction. Reordering
    // placements or replacing a layer-only mesh cannot invalidate opaque data.
    bool const joining_rays = ray_queries && ray_build_.share_indexed_triangles && !rays_.has_geometry() && !ray_build_pending_;
    bool const visibility_sources_changed = visibility_geometry_ && [&] {
        auto const& atlas = *visibility_geometry_->atlas;
        if (joining_rays && !atlas.direct() && resident_table_bytes_[visibility_layers_])
            return true;
        if (bindings_changed && std::ranges::any_of(atlas.sources(), [&](auto const& source) {
                auto const it = new_meshes.find(source.get());
                return it == new_meshes.end() || (atlas.direct() && it->second != meshes_.at(source.get()));
            }))
            return true;
        auto missing = [&](auto const& row) {
            return row.mesh->topology == assets::MeshTopology::Triangles &&
                   (generated || (row.readers.camera && (visibility_layers_ || !view_layer(row)))) && !atlas.contains(*row.mesh);
        };
        // Immutable rows were covered at publication. Mesh removals and
        // direct stream replacements were checked above.
        if (stable_rows)
            return std::ranges::any_of(refreshed, [&](unsigned i) { return missing(sections[i]); });
        return std::ranges::any_of(sections, missing);
    }();
    stats.mesh_uploads = static_cast<unsigned>(new_mesh_sources.size());
    stats.meshes_in_use = static_cast<unsigned>(new_meshes.size());
    std::optional<std::span<unsigned const>> candidates;
    if (stable_rows)
        candidates.emplace(refreshed);
    auto changes = compact_pose ? pose_changes : scene::compare_world_sections(instances_, sections, candidates);
    if (particle_change) {
        changes.geometry = changes.mesh_or_pose = changes.unknown_bounds = true;
        changes.casters |= (particles_ && particles_->source->prototype.map_caster()) ||
                           (world.particle_batch && world.particle_batch->prototype.map_caster());
    }
    // A detail refresh can exceed the bounded history even though every
    // caster is known. The shadow cache consumes this publication immediately,
    // so recover its exact footprints without growing the retained journal.
    std::vector<scene::Bounds> overflow_casters;
    if (changes.casters && changes.unknown_bounds && !particle_change && !instances_.empty() && shadows.tracks_local_pages() &&
        (!local_views_changed || world.animation_layout)) {
        // Paging may expand or collapse one authored section. Compare
        // identities rather than invalidating every subsequent shifted row.
        auto const include = [&](SceneInstance const* before, SceneInstance const* after) {
            auto const part = scene::compare_world_sections(std::span(before, before ? 1U : 0U), std::span(after, after ? 1U : 0U));
            if (part.unknown_bounds)
                return false;
            for (auto const& footprint : std::span(part.footprints).first(part.count)) {
                if (footprint.caster)
                    overflow_casters.push_back(footprint.bounds);
            }
            return true;
        };
        if (stable_rows) {
            for (std::size_t n = 0; n < refreshed.size(); ++n) {
                auto i = refreshed[n];
                if (!include(&old_row(n, i), &sections[i])) {
                    overflow_casters.clear();
                    break;
                }
            }
        } else {
            std::unordered_multimap<SurfaceKey, SceneInstance const*, SurfaceKeyHash> previous;
            for (auto const& row : instances_) {
                if (row.map_caster())
                    previous.emplace(row.surface_key(), &row);
            }
            bool const known = std::ranges::all_of(sections, [&](auto const& row) {
                if (!row.map_caster())
                    return true;
                auto const match = previous.find(row.surface_key());
                if (match == previous.end())
                    return include(nullptr, &row);
                auto const* old = match->second;
                previous.erase(match);
                return include(old, &row);
            });
            if (!known || !std::ranges::all_of(previous, [&](auto const& item) { return include(item.second, nullptr); }))
                overflow_casters.clear();
        }
    }
    bool const geometry_changed = changes.geometry;
    // Layer materials affect batching even for casters. Only camera
    // readers participate in ordered composition.
    bool const                     layer_flags_changed = !same_sections([](auto const& a, auto const& b) {
        return view_layer(a) == view_layer(b) && (!view_layer(a) || a.readers.camera == b.readers.camera);
    });
    std::optional<GeometryRecords> staged_records;
    if (changes.membership ||
        !same_sections([](auto const& a, auto const& b) { return a.surface_key() == b.surface_key() && a.membership() == b.membership(); }))
        staged_records.emplace(records_.stage(sections));
    auto const membership = (staged_records ? *staged_records : records_).rows();
    bool const caster_flags_changed = !same_sections([](auto const& a, auto const& b) { return a.map_caster() == b.map_caster(); });
    // Residency and projected error policy can change without replacing vertex/index storage.
    bool const selection_changed = !same_sections(
        [](auto const& a, auto const& b) { return a.mesh_clusters == b.mesh_clusters && position_coverage(a) == position_coverage(b); });
    bool const layout_changed = roles_changed || layer_flags_changed || caster_flags_changed || bindings_changed || selection_changed;
    std::optional<FrustumCulling::BoundsPatch> bounds_patch;
    if (geometry_changed && !layout_changed && retain_meshes && stable_rows && stable_layout) {
        bounds_patch = culling_.prepare_patch(batches_, refreshed, [&](unsigned i, unsigned cluster) {
            return placement_bounds(sections[i], membership[i].readers, cluster);
        });
    }
    // Logical replacement can invalidate identity and history without changing
    // any draw argument or bound. Only reuse when physical slots match exactly.
    bool const same_draw_inputs = geometry_changed && !layout_changed && !bounds_patch && retain_meshes && !generated && !particles_ &&
                                  bool(world.animation_layout) == bool(animation_layout_) &&
                                  same_sections([](auto const& a, auto const& b) {
                                      return std::memcmp(&a.transform, &b.transform, sizeof(a.transform)) == 0 &&
                                             std::memcmp(&a.bounds, &b.bounds, sizeof(a.bounds)) == 0;
                                  });
    bool const batches_changed = layout_changed || (geometry_changed && !bounds_patch && !same_draw_inputs);
    std::vector<CullingBatch> batches, shadow_batches;
    // Topology belongs to the resident mesh set. Layer indices depend on
    // membership and row order, not on transforms or other material edits.
    NonTriangleTopologies nontriangles;
    if (bindings_changed)
        for (auto const& entry : new_meshes) {
            auto const topology = entry.first->topology;
            if (topology != assets::MeshTopology::Triangles)
                nontriangles.set(static_cast<unsigned>(topology));
        }
    std::vector<unsigned>      view_layers;
    decltype(page_placements_) next_ranges;
    if (batches_changed) {
        for (unsigned row = 0; row < sections.size(); ++row) {
            auto const& instance = sections[row];
            if (instance.mesh_page)
                next_ranges.try_emplace(instance.mesh.get());
            if (layer_flags_changed && instance.readers.camera && view_layer(instance))
                view_layers.push_back(row);
        }
    }
    if (!reuse && !pending_textures)
        pending_textures.emplace(material_textures_.prepare(sections, stream_cpu_mib));
    auto const& textures = reuse ? material_textures_.current() : *pending_textures;
    stats.texture_uploads = reuse ? 0U : textures.uploads;
    std::vector<InstanceData>        new_data;
    std::vector<GpuAdvancedMaterial> new_advanced;
    // Stage edits separately until all fallible publication work succeeds.
    // Ray preparation reads a contiguous instance table. Material patches
    // have no such consumer and can stay compact for either path.
    bool const compact_data = stable_rows && !ray_queries;
    bool const compact_advanced = stable_rows && advanced_material_buffer_;
    if (stable_rows) {
        if (!compact_data)
            new_data = instance_data_;
        if (!compact_advanced)
            new_advanced = advanced_materials_;
        new_data.resize(compact_data ? refreshed.size() : sections.size());
        new_advanced.resize(compact_advanced ? refreshed.size() : sections.size());
        for (std::size_t n = 0; n < refreshed.size(); ++n) {
            auto const i = refreshed[n];
            new_data[compact_data ? n : i] = gpu_instance(sections[i], textures, i);
            new_advanced[compact_advanced ? n : i] = gpu_advanced_material(sections[i], textures);
        }
    } else if (generated) {
        new_data.assign(sections.size(), generated->prototype);
        new_advanced.assign(sections.size(), gpu_advanced_material(sections.front(), textures));
    } else {
        new_data.reserve(sections.size());
        new_advanced.reserve(sections.size());
        for (unsigned i = 0U; i < sections.size(); ++i) {
            new_data.push_back(gpu_instance(sections[i], textures, i));
            new_advanced.push_back(gpu_advanced_material(sections[i], textures));
        }
    }
    auto const advanced_bytes = std::as_bytes(std::span(new_advanced));
    auto const staged_equal = [&](auto const& before, auto const& staged, bool compact, auto same) {
        if (!compact)
            return rows_equal(before, staged, same);
        for (std::size_t n = 0; n < refreshed.size(); ++n)
            if (!same(before[refreshed[n]], staged[n]))
                return false;
        return true;
    };
    bool const advanced_changed = !staged_equal(advanced_materials_, new_advanced, compact_advanced, [](auto const& a, auto const& b) {
        return std::memcmp(&a, &b, sizeof(GpuAdvancedMaterial)) == 0;
    });
    bool const surfaces_changed = !same_sections(same_surface);
    // A changed source can invalidate links on unchanged camera rows.
    bool const receiver_sources_changed =
        staged_records
            ? staged_records->has_receiver_sources() || records_.has_receiver_sources()
            : records_.has_receiver_sources() && !same_sections([](auto const& a, auto const& b) {
                  bool const source = exact_shadow_source(a);
                  return source == exact_shadow_source(b) && (!source || std::memcmp(&a.transform, &b.transform, sizeof(a.transform)) == 0);
              });
    bool const medium_changed = !same_sections([](auto const& a, auto const& b) {
        return a.material.medium_inside_density == b.material.medium_inside_density &&
               a.material.medium_inside_spectrum == b.material.medium_inside_spectrum &&
               a.material.medium_outside_spectrum == b.material.medium_outside_spectrum &&
               a.material.medium_outside_density == b.material.medium_outside_density;
    });
    bool const materials_changed = medium_changed || advanced_changed ||
                                   !staged_equal(instance_data_, new_data, compact_data, same_gpu_material) ||
                                   (!reuse && material_textures_.changed(textures));
    // An identical resident surface table can lose or regain off-screen
    // coverage. No row diff can bound the influence of a missing caster.
    bool const coverage_changed = excluded_cells_ != world.excluded_cells;
    if (coverage_changed) {
        changes.casters = changes.unknown_bounds = true;
        changes.count = 0;
        overflow_casters.clear();
    }
    bool const temporal_changed =
        coverage_changed || surfaces_changed || materials_changed || lights_changed || environment_changed || caster_flags_changed;

    changes.materials = materials_changed;
    changes.lights = lights_changed;
    changes.environment = environment_changed;
    // Logical membership can change without replacing either table. Keep at
    // most twice the required allocation blocks. A removed row is outside
    // the view and must be staged again even if its slot is later reused.
    bool const resized = sections.size() != instances_.size();
    auto       fits = [&](ID3D12Resource* buffer, std::size_t stride) {
        if (!buffer || sections.empty())
            return false;
        auto const     capacity = buffer->GetDesc().Width;
        constexpr auto block = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
        auto const     bytes = sections.size() * stride;
        return bytes <= capacity && capacity / block <= 2 * ((bytes + block - 1) / block);
    };
    bool const replace_instances =
        generated != particles_ || (resized && (generated || !fits(instance_buffer_.Get(), sizeof(InstanceData))));
    std::vector<RayInstanceInput> placements;
    bool const                    background = defer_rays && ray_build_.asynchronous;
    bool                          pending = ray_queries && !prepare_ray_meshes(sections, membership, new_meshes, background, stats);
    if (ray_queries && !pending) {
        placements = ray_placements(sections, membership, new_meshes, stats);
    }

    using InstanceUpdate = FrustumCulling::UpdateRange;
    std::vector<InstanceUpdate> updates;
    std::vector<InstanceData>   dirty_data;
    if (!replace_instances && !generated) {
        auto const count = stable_rows ? refreshed.size() : sections.size();
        for (std::size_t i = 0; i < count; ++i) {
            auto const  row = stable_rows ? refreshed[i] : i;
            auto const& staged = new_data[compact_data ? i : row];
            if (row < instance_data_.size() && same_instance_data(instance_data_[row], staged))
                continue;
            dirty_data.push_back(staged);
            if (updates.empty() || updates.back().first + updates.back().count != row)
                updates.push_back({row, 0});
            ++updates.back().count;
        }
    }
    auto const instance_bytes = replace_instances && !generated ? std::as_bytes(std::span(new_data)) : std::as_bytes(std::span(dirty_data));
    std::vector<graphics::StaticBufferUpload> uploads;
    if (replace_instances && !instance_bytes.empty()) {
        uploads.push_back({.bytes = instance_bytes,
                           .final_state = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE,
                           .name = L"Scene instances",
                           .subsystem = graphics::MemorySubsystem::Scene,
                           .reserve_tail = true});
    }
    // Keep an unchanged-size material SRV resident. Stage only changed rows,
    // alongside the transform ranges in the same direct queue submission.
    bool const                       patch_advanced = advanced_changed && !generated && !particles_ && advanced_material_buffer_ &&
                                                      (!resized || fits(advanced_material_buffer_.Get(), sizeof(GpuAdvancedMaterial)));
    std::vector<InstanceUpdate>      material_updates;
    std::vector<GpuAdvancedMaterial> dirty_materials;
    if (patch_advanced) {
        auto const count = stable_rows ? refreshed.size() : new_advanced.size();
        for (std::size_t row = 0; row < count; ++row) {
            auto const  i = stable_rows ? refreshed[row] : row;
            auto const& staged = new_advanced[compact_advanced ? row : i];
            if (i < advanced_materials_.size() && std::memcmp(&staged, &advanced_materials_[i], sizeof(GpuAdvancedMaterial)) == 0)
                continue;
            if (material_updates.empty() || material_updates.back().first + material_updates.back().count != i)
                material_updates.push_back({i, 0});
            ++material_updates.back().count;
            dirty_materials.push_back(staged);
        }
    }
    auto const material_bytes = std::as_bytes(std::span(dirty_materials));
    bool const replace_advanced = advanced_changed && !patch_advanced;
    auto const advanced_buffer_index = uploads.size();
    if (replace_advanced && !advanced_bytes.empty()) {
        uploads.push_back({.bytes = advanced_bytes,
                           .final_state = D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE,
                           .name = L"Advanced material source rows",
                           .subsystem = graphics::MemorySubsystem::Materials,
                           .reserve_tail = true});
    }
    auto const light_buffer_index = uploads.size();
    auto const local_matrices = pending_atlas ? pending_atlas->matrices() : std::span<XMFLOAT4X4 const>(local_shadow_views);
    auto const local_shadow_bytes = std::as_bytes(local_matrices);
    bool const has_local_views = !local_matrices.empty();
    if (lights_changed) {
        uploads.push_back({.bytes = light_bytes,
                           .final_state = D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE,
                           .name = L"Scene lights",
                           .subsystem = graphics::MemorySubsystem::Scene});
        uploads.push_back({.bytes = std::as_bytes(std::span(light_tree)),
                           .final_state = D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE,
                           .name = L"Spatial light tree",
                           .subsystem = graphics::MemorySubsystem::Scene});
        if (has_local_views) {
            uploads.push_back({.bytes = local_shadow_bytes,
                               .final_state = D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE,
                               .name = L"Local shadow matrices",
                               .subsystem = graphics::MemorySubsystem::Shadows});
        }
    }
    auto const                           ray_buffer_start = uploads.size();
    std::optional<RayScene::Publication> ray_publication;
    if (ray_queries && !pending) {
        ray_publication = rays_.prepare(placements, new_data, uploads, stats, split_ray_geometry_, effective_ray_build(),
                                        background && can_defer_atlas(sections, split_ray_geometry_));
        pending = !ray_publication;
    } else {
        rays_.cancel_atlas();
        if (!ray_queries && (rays_.has_geometry() || ray_build_pending_)) {
            // An indexed atlas can own the final reference to draw streams.
            // Stage an empty publication so the ordinary rollback and fence
            // paths also cover the last reader leaving the World.
            ray_publication = rays_.prepare({}, {}, uploads, stats, split_ray_geometry_, effective_ray_build(), false);
        }
    }
    auto                                       buffers = graphics::upload_static_buffers(graphics_, uploads);
    std::optional<FrustumCulling::Publication> culling_publication;

    if (batches_changed) {
        culling_publication = prepare_batches(sections, membership, new_meshes, generated ? generated->bounds.Get() : nullptr, batches,
                                              shadow_batches, world.animation_layout != nullptr, stats);
        // Include all aliases of a page payload. A non-page alias must
        // reject replacement before removing the shared mesh resource.
        if (!next_ranges.empty()) {
            for (auto const& batch : batches) {
                auto const it = next_ranges.find(sections[batch.first].mesh.get());
                if (it != next_ranges.end())
                    it->second.push_back({batch.first, batch.count});
            }
        }
    }
    // The uploads above are independent of particle generation. Order the first graphics consumer after them.
    if (generated)
        generated->publish_to_graphics(graphics_);
    // A committed one-to-one history already owns every static key. Preserve
    // old transforms through the draw and commit only the moving slots.
    bool const patch_history = stable_rows && stable_layout && geometry_changed && !surfaces_changed && !receiver_sources_changed &&
                               retain_meshes && previous_surface_revision_ == surface_revision_ &&
                               previous_surfaces_.size() == instances_.size();
    std::vector<std::size_t> changed_history;
    if (patch_history)
        changed_history.assign(refreshed.begin(), refreshed.end());
    std::optional<decltype(previous_surfaces_)> still_present;
    if (surfaces_changed && !previous_surfaces_.empty()) {
        // Preserve an exact deformation predecessor. Unrelated mesh replacement
        // or a skipped pose breaks correspondence even if the durable ID stays.
        static_cast<void>(still_present.emplace());
        for (auto const& instance : sections) {
            auto const key = instance.surface_key();
            if (auto const found = previous_surfaces_.find(key);
                found != previous_surfaces_.end() && continuous_pose(found->second.mesh, instance.mesh)) {
                static_cast<void>(still_present->emplace(key, found->second));
            }
        }
    }
    std::vector<ID3D12Resource*> retiring;
    bool const invalidate_path_data = (path_data_ || mesh_light_count_) && (geometry_changed || surfaces_changed || materials_changed);
    if (invalidate_path_data && path_data_) {
        retiring.push_back(path_data_.Get());
    }
    if (visibility_sources_changed) {
        retiring.push_back(visibility_geometry_->buffer.Get());
    }
    if (replace_instances && instance_buffer_ != nullptr) {
        retiring.push_back(instance_buffer_.Get());
    }
    if (replace_advanced && advanced_material_buffer_ != nullptr) {
        retiring.push_back(advanced_material_buffer_.Get());
    }
    if (environment_source_changed && environment_texture_ != nullptr) {
        retiring.push_back(environment_texture_->texture.resource.Get());
        if (environment_texture_->filtered.resource)
            retiring.push_back(environment_texture_->filtered.resource.Get());
    }
    if (bindings_changed) {
        std::unordered_map<ID3D12Resource*, ID3D12Resource*> retired_pools;
        for (auto const& [source, mesh] : meshes_) {
            auto const replacement = new_meshes.find(source);
            if (replacement != new_meshes.end() && replacement->second == mesh) {
                continue;
            }
            if (mesh->pooled) {
                retired_pools.emplace(mesh->vertices.Get(), mesh->indices.Get());
                continue;
            }
            if (!mesh->vertices)
                continue;
            retiring.push_back(mesh->vertices.Get());
            if (mesh->indices.Get() != mesh->vertices.Get()) {
                retiring.push_back(mesh->indices.Get());
            }
            if (mesh->previous_vertices) {
                retiring.push_back(mesh->previous_vertices.Get());
            }
        }
        // Defer a shared pair once, when this scene drops its last member.
        if (!retired_pools.empty()) {
            for (auto const& entry : new_meshes) {
                retired_pools.erase(entry.second->vertices.Get());
            }
            for (auto const& [vertices, indices] : retired_pools) {
                retiring.push_back(vertices);
                retiring.push_back(indices);
            }
        }
    }
    if (lights_changed) {
        retiring.push_back(light_buffer_.Get());
        retiring.push_back(light_tree_buffer_.Get());
        retiring.push_back(local_shadow_matrices_.Get());
        if (pending_atlas && local_shadows.layers()) {
            retiring.push_back(&local_shadows.resource());
        }
    }
    if (culling_publication) {
        auto const resources = culling_.retired_resources(*culling_publication);
        static_cast<void>(retiring.insert(retiring.end(), resources.begin(), resources.end()));
    }
    if (!reuse)
        material_textures_.retiring_resources(textures, retiring);
    if (ray_publication) {
        rays_.retiring_resources(*ray_publication, retiring);
    }
    graphics_.defer_release(retiring);
    if (!updates.empty() || !material_updates.empty() || bounds_patch) {
        stats.culling_patch_bytes = bounds_patch ? bounds_patch->data.size() * sizeof(CullingBounds) : 0;
        auto const            dirty_bytes = std::as_bytes(std::span(dirty_data));
        auto const            total_bytes = dirty_bytes.size() + material_bytes.size() + stats.culling_patch_bytes;
        auto                  dirty_upload = graphics_.stage_upload(total_bytes);
        constexpr D3D12_RANGE no_read{.Begin = 0U, .End = 0U};
        void*                 mapped = nullptr;
        graphics::check(dirty_upload->Map(0U, &no_read, &mapped), "Map instance upload arena");
        auto destination = std::ranges::copy(dirty_bytes, static_cast<std::byte*>(mapped)).out;
        destination = std::ranges::copy(material_bytes, destination).out;
        if (bounds_patch)
            std::ranges::copy(std::as_bytes(std::span(bounds_patch->data)), destination);
        D3D12_RANGE const written{.Begin = 0U, .End = total_bytes};
        dirty_upload->Unmap(0U, &written);
        std::vector<ID3D12Resource*> references{dirty_upload.Get()};
        if (!updates.empty())
            references.push_back(instance_buffer_.Get());
        if (!material_updates.empty())
            references.push_back(advanced_material_buffer_.Get());
        if (bounds_patch)
            references.push_back(bounds_patch->target);
        graphics_.retain_upload_targets(references);
        auto&       list = graphics_.begin();
        std::size_t source_offset = 0U;
        auto patch = [&](ID3D12Resource* target, D3D12_RESOURCE_STATES state, std::span<InstanceUpdate const> ranges, std::size_t stride) {
            if (ranges.empty())
                return;
            Device::transition(list, *target, state, D3D12_RESOURCE_STATE_COPY_DEST);
            for (auto const [first, count] : ranges) {
                auto const length = count * stride;
                list.CopyBufferRegion(target, first * stride, dirty_upload.Get(), source_offset, length);
                source_offset += length;
            }
            Device::transition(list, *target, D3D12_RESOURCE_STATE_COPY_DEST, state);
        };
        patch(instance_buffer_.Get(), D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE, updates,
              sizeof(InstanceData));
        patch(advanced_material_buffer_.Get(), D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE, material_updates, sizeof(GpuAdvancedMaterial));
        if (bounds_patch)
            patch(bounds_patch->target, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, bounds_patch->ranges, sizeof(CullingBounds));
        graphics_.submit(false);
        if (bounds_patch)
            culling_.invalidate_decisions();
    }
    if (invalidate_path_data) {
        mesh_light_count_.reset();
        path_media_ = {};
        static_cast<void>(path_data_.Reset());
        structured_view(graphics_.native(), nullptr, 1U, graphics::d3d_uint<sizeof(PathWord)>(), srvs_.cpu(path_data_srv));
    }
    if (previous_visibility_ && !std::ranges::any_of(sections, [](auto const& row) { return row.mesh_page != 0; }))
        previous_visibility_.reset();
    if (visibility_sources_changed) {
        invalidate_visibility(std::ranges::any_of(sections, [](auto const& row) { return row.mesh_page != 0; }));
    }

    if (replace_instances) {
        instance_buffer_ = generated                ? generated->instances
                           : instance_bytes.empty() ? ComPtr<ID3D12Resource>{}
                                                    : std::move(buffers.front());
    }
    if (replace_instances || resized) {
        structured_view(graphics_.native(), instance_buffer_.Get(), std::max(1U, static_cast<unsigned>(sections.size())),
                        graphics::d3d_uint<sizeof(InstanceData)>(), srvs_.cpu(visibility_instances_srv));
    }
    if (replace_advanced) {
        advanced_material_buffer_ = advanced_bytes.empty() ? ComPtr<ID3D12Resource>{} : std::move(buffers[advanced_buffer_index]);
    }
    if (replace_advanced || resized) {
        structured_view(graphics_.native(), advanced_material_buffer_.Get(), std::max(1U, static_cast<unsigned>(sections.size())),
                        graphics::d3d_uint<sizeof(GpuAdvancedMaterial)>(), srvs_.cpu(advanced_materials_srv));
    }
    if (culling_publication) {
        culling_.publish(std::move(*culling_publication));
    }
    stats.instance_bytes = instance_bytes.size() + particle_status.uploaded_bytes;
    if (environment_source_changed) {
        environment_texture_ = std::move(next_environment);
        if (environment_texture_ != nullptr) {
            environment_texture_->texture.write_srv(graphics_.native(), srvs_.cpu(environment_srv));
            auto const& filtered = environment_texture_->filtered;
            (filtered.resource ? filtered : environment_texture_->texture).write_srv(graphics_.native(), srvs_.cpu(environment_filter_srv));
        } else {
            constexpr D3D12_SHADER_RESOURCE_VIEW_DESC view{
                .Format = scene_color_format,
                .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
                .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
                .Texture2D = {.MostDetailedMip = 0U, .MipLevels = 1U, .PlaneSlice = 0U, .ResourceMinLODClamp = 0.0F}};
            graphics_.native().CreateShaderResourceView(nullptr, &view, srvs_.cpu(environment_srv));
            graphics_.native().CreateShaderResourceView(nullptr, &view, srvs_.cpu(environment_filter_srv));
        }
    }
    environment_ = std::move(pending_environment);
    bool const radiance_changed = coverage_changed || geometry_changed || selection_changed || materials_changed ||
                                  stats.instance_bytes != 0U || lights_changed || environment_changed || caster_flags_changed;
    world_bounds_ = world.bounds;
    source_lights_ = std::move(world.lights);

    if (batches_changed) {
        page_placements_ = std::move(next_ranges);
        batches_ = std::move(batches);
        shadow_batches_ = std::move(shadow_batches);
    }
    if (bindings_changed) {
        nontriangles_ = nontriangles;
        std::erase_if(layer_ranges_, [&](auto const& item) { return !new_meshes.contains(item.first); });
    }
    if (layer_flags_changed)
        view_layers_ = std::move(view_layers);
    if (!reuse)
        material_textures_.publish(std::move(*pending_textures));
    if (!retain_meshes)
        meshes_ = std::move(staged_meshes);
    // A pose cannot change stream sizes or pool identity. Camera roles
    // affect both source sets. Ordered layers are included in path views.
    if (!retain_meshes || roles_changed || joining_rays)
        visibility_bytes_ = {};
    else if (layer_flags_changed)
        visibility_bytes_[0].reset();
    if (lights_changed) {
        auto const coverage = shadow_atlas_coverage(std::span(lights).subspan(1));
        if (coverage.unmapped || coverage.shared) {
            core::log_format(
                core::LogLevel::Warning, "renderer",
                "Raster shadow atlas ({} layers): {} light samples without maps, {} sharing projections. Direct lighting remains enabled.",
                shadows.layer_budget(), coverage.unmapped, coverage.shared);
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
        // Row zero owns the dedicated visibility pass. The remaining rows
        // include secondary directional lights and may lack atlas space.
        local_shadow_lights_ = std::any_of(lights.begin() + 1, lights.end(), [](auto const& light) { return light.shadows != 0; });
        lights_ = std::move(lights);
    }
    if (geometry_changed || surfaces_changed || receiver_sources_changed) {
        ++surface_revision_;
    }
    if (still_present) {
        previous_surfaces_.swap(*still_present);
    }
    if (stable_rows) {
        for (std::size_t n = 0; n < refreshed.size(); ++n) {
            auto i = refreshed[n];
            transport_.apply(old_row(n, i), -1);
            transport_.apply(sections[i], 1);
        }
        stats.transport_rows = refreshed.size();
    } else {
        transport_ = {};
        for (auto const& row : sections)
            transport_.apply(row, 1);
        stats.transport_rows = sections.size();
    }
    if (staged_records)
        records_ = std::move(*staged_records);
    animation_layout_ = std::move(world.animation_layout);
    pending_surface_rows_.clear();
    if (compact_pose)
        transaction.staged = false;
    else
        instances_ = std::move(sections);
    if (bool(particles_) != bool(generated))
        reset_surface_history();
    if (generated)
        particle_surfaces_ = std::move(surfaces);
    particles_ = std::move(generated);
    particle_status_ = particle_status;
    auto const commit_rows = [&](auto& resident, auto& staged, bool compact) {
        if (!compact) {
            resident = std::move(staged);
            return;
        }
        for (std::size_t n = 0; n < refreshed.size(); ++n)
            resident[refreshed[n]] = staged[n];
    };
    commit_rows(instance_data_, new_data, compact_data);
    commit_rows(advanced_materials_, new_advanced, compact_advanced);
    if (patch_history)
        pending_surface_rows_ = std::move(changed_history);
    if (ray_publication) {
        rays_.publish(std::move(*ray_publication), std::span(buffers).subspan(ray_buffer_start));
    }
    if (pending || !ray_queries)
        rays_.invalidate();
    excluded_cells_ = std::move(world.excluded_cells);
    ray_build_pending_ = pending;
    cell_source_ = !excluded_cells_.empty() && (pending || rays_.prepared_acceleration()) ? std::move(world.cell_source) : nullptr;

    bool const reset_atlas = local_views_changed || pending_atlas.has_value();
    publish_changes(changes, shadows, world.camera.near_distance_m, reset_atlas, overflow_casters);
    return {.stats = stats, .radiance_changed = radiance_changed, .temporal_changed = temporal_changed};
}

void RenderScene::publish_changes(scene::WorldChanges& changes, ShadowSystem& shadows, float near_distance, bool reset_atlas,
                                  std::span<scene::Bounds const> overflow_casters) {
    if (changes.casters) {
        for (auto const& light : lights_) {
            if (light.shadows)
                changes.include_shadow_reach(light.kind == 0U, light.range);
        }
    }

    // Atlas projection changes are independent of caster motion. Local pages
    // consume every publication, even while the view does not draw shadows.
    auto const previous = changes_.current();
    changes_.publish(changes);
    auto const casters = changes_.since(previous, scene::ChangeConsumer::ShadowCasters);
    shadows.publish(world_bounds_, lights_.front().direction, near_distance, casters.full || casters.count, reset_atlas,
                    casters.full ? std::span<scene::Bounds const>(overflow_casters) : casters.bounds(), lights_, source_lights_,
                    animation_layout_ != nullptr);
}

ParticleInstanceStatus RenderScene::particle_instances() const {
    auto status = particle_status_;
    if (particles_)
        status.generation_ms = particles_->elapsed(graphics_);
    return status;
}

void RenderScene::SurfaceSlot::mark_dirty(std::span<std::size_t const> rows) {
    dirty.insert(dirty.end(), rows.begin(), rows.end());
    std::ranges::sort(dirty);
    auto tail = std::ranges::unique(dirty);
    dirty.erase(tail.begin(), tail.end());
}

D3D12_GPU_VIRTUAL_ADDRESS RenderScene::surface_instances(unsigned const frame_slot, std::uint64_t& written_bytes) {
    if (particles_) {
        auto&          surface = particle_surfaces_.at(frame_slot);
        auto const     count = particles_->source->count;
        auto&          list = graphics_.recording_list();
        auto const     offset = visibility_geometry_ ? visibility_geometry_->atlas->offset(*particles_->source->prototype.mesh) : 0U;
        constexpr auto write = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        Device::transition(list, *surface.Get(), D3D12_RESOURCE_STATE_COMMON, write);
        resources_.particle_builder(particle_shaders_).history(particles_, previous_particles_, *surface.Get(), offset);
        Device::transition(list, *surface.Get(), write, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
        structured_view(graphics_.native(), surface.Get(), count, graphics::d3d_uint<sizeof(GpuSurfaceInstance)>(),
                        srvs_.cpu(primary_instances_srv));
        return surface->GetGPUVirtualAddress();
    }
    auto&      slot = surface_slots_.at(frame_slot);
    auto const record_count = std::max<std::uint64_t>(1U, instances_.size());
    auto const publish = [&] {
        structured_view(graphics_.native(), slot.buffer.Get(), static_cast<unsigned>(record_count),
                        graphics::d3d_uint<sizeof(GpuSurfaceInstance)>(), srvs_.cpu(primary_instances_srv));
        return slot.buffer->GetGPUVirtualAddress();
    };
    bool const current = slot.current_revision == surface_revision_ && slot.previous_revision == previous_surface_revision_;
    if (current && slot.dirty.empty())
        return publish();
    // A row-preserving edit advances the current pose before the previous
    // pose is committed. Atlas replacement or any revision gap requires
    // fresh offsets and history for the entire slot.
    bool const incremental = current || (!pending_surface_rows_.empty() && surface_revision_ == previous_surface_revision_ + 1U &&
                                         slot.current_revision == previous_surface_revision_ &&
                                         slot.previous_revision == previous_surface_revision_ && slot.buffer);
    if (incremental && !current) {
        slot.mark_dirty(pending_surface_rows_);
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
    auto const count = incremental ? slot.dirty.size() : instances_.size();
    for (std::size_t n = 0U; n < count; ++n) {
        auto const  i = incremental ? slot.dirty[n] : n;
        auto const& instance = instances_[i];
        auto const  previous = previous_surfaces_.find(instance.surface_key());
        bool const  has_previous = previous != previous_surfaces_.end() && continuous_pose(previous->second.mesh, instance.mesh);
        bool const  previous_pose = has_previous && previous->second.mesh != instance.mesh;
        // Hierarchy pages append simplified clusters after the source triangles.
        // Encode first proxy triangle + 1 in the spare high bits. A fully
        // exact page needs no per-pixel correction.
        unsigned proxy = 0;
        unsigned source = ~0U;
        if (has_proxy_triangles(instance)) {
            auto const first = exact_triangle_prefix(instance);
            if (first >= 0x07ff'ffff)
                throw std::overflow_error("Proxy triangle range exceeds the surface record.");
            proxy = first + 1;
            if (instance.mesh_page && !instance.readers.caster) {
                proxy |= 1U << 27U;
                auto const row = records_.rows()[i].ray_source;
                if (row < instances_.size() && exact_shadow_source(instances_[row]) &&
                    std::memcmp(&instance.transform, &instances_[row].transform, sizeof(instance.transform)) == 0)
                    source = row;
            }
        }
        records[i] = {.previous_transform = has_previous ? previous->second.transform : instance.transform,
                      .entity_id = {static_cast<std::uint32_t>(instance.id), static_cast<std::uint32_t>(instance.id >> 32)},
                      .has_previous = (has_previous ? (previous_pose ? 3U : 1U) : 0U) |
                                      (static_cast<unsigned>(instance.page_residency) << 2U) | (proxy << 4U),
                      .geometry_offset = visibility_geometry_ && visibility_geometry_->atlas->contains(*instance.mesh)
                                             ? visibility_geometry_->atlas->offset(*instance.mesh)
                                             : 0U,
                      .ray_source = source};
    }
    written_bytes = incremental ? count * sizeof(GpuSurfaceInstance) : bytes;
    D3D12_RANGE const written{.Begin = incremental ? slot.dirty.front() * sizeof(GpuSurfaceInstance) : 0U,
                              .End = incremental ? (slot.dirty.back() + 1U) * sizeof(GpuSurfaceInstance) : bytes};
    slot.buffer->Unmap(0U, &written);
    slot.dirty.clear();
    slot.current_revision = surface_revision_;
    slot.previous_revision = previous_surface_revision_;
    return publish();
}

void RenderScene::finish_surface_frame() {
    if (particles_) {
        previous_particles_ = particles_;
        return;
    }
    if (previous_surface_revision_ == surface_revision_) {
        return;
    }
    if (!pending_surface_rows_.empty()) {
        for (auto const row : pending_surface_rows_) {
            auto const& instance = instances_[row];
            previous_surfaces_.insert_or_assign(instance.surface_key(),
                                                PreviousSurface{.mesh = instance.mesh, .transform = instance.transform});
        }
        // The freshly drawn slot also needs its previous transform advanced
        // before reuse, even if the next frame is stationary.
        if (surface_revision_ == previous_surface_revision_ + 1U) {
            for (auto& slot : surface_slots_) {
                if (!slot.buffer || slot.previous_revision != previous_surface_revision_ ||
                    (slot.current_revision != previous_surface_revision_ && slot.current_revision != surface_revision_))
                    continue;
                slot.mark_dirty(pending_surface_rows_);
                slot.current_revision = slot.previous_revision = surface_revision_;
            }
        }
        pending_surface_rows_.clear();
        previous_surface_revision_ = surface_revision_;
        return;
    }
    decltype(previous_surfaces_) next;
    next.reserve(instances_.size());
    for (auto const& instance : instances_) {
        if (instance.id != 0U) {
            static_cast<void>(
                next.emplace(instance.surface_key(), PreviousSurface{.mesh = instance.mesh, .transform = instance.transform}));
        }
    }
    previous_surfaces_ = std::move(next);
    previous_surface_revision_ = surface_revision_;
}

void RenderScene::reset_surface_history() {
    previous_particles_.reset();
    previous_surfaces_.clear();
    pending_surface_rows_.clear();
    previous_surface_revision_ = 0U;
}

void RenderScene::draw_ordered_depth(ID3D12GraphicsCommandList& list, bool recovery) const {
    // Split only at a submission boundary. A pooled leader can issue
    // multiple adjacent rows, and its followers must never be resubmitted.
    // With strict LESS all ties belong to the earliest surviving primitive.
    auto const batches = std::span(batches_);
    // A single instanced mesh may occupy many ordered ExecuteIndirect
    // blocks. Split at a block boundary without rebuilding the draw table.
    // Whole-mesh commands have one row per instance. Cluster commands can
    // straddle blocks and use a different block capacity.
    if (batches.size() == 1 && batches.front().command_count == 1 && batches.front().block_count > 1) {
        auto       part = batches.front();
        auto const prefix = part.block_count / 2;
        auto const rows = prefix * IndirectDrawLayout::instance_block_rows;
        if (recovery) {
            part.first_block += prefix;
            part.block_count -= prefix;
            part.first += rows;
            part.count -= rows;
        } else {
            part.block_count = prefix;
            part.count = rows;
        }
        draw_batches(list, {&part, 1}, {.indirect = true}, true);
        return;
    }
    std::size_t split = 0;
    while (split < (batches.size() + 1) / 2)
        split += batches[split].submission_span;
    draw_batches(list, recovery ? batches.subspan(split) : batches.first(split), {.indirect = true}, true);
}

void RenderScene::draw(ID3D12GraphicsCommandList& list, bool const use_culling, bool const include_view_layers) const {
    draw_batches(list, batches_, {.indirect = use_culling}, !include_view_layers);
}

void RenderScene::draw(ID3D12GraphicsCommandList& list, bool const use_culling, PrimitivePipelines const& pipelines,
                       bool const include_view_layers, bool const nontriangles_only, GeometryDrawCounts* recorded_draws) const {
    draw_batches(list, batches_, {.indirect = use_culling}, !include_view_layers, &pipelines, nontriangles_only, recorded_draws);
}

std::vector<ViewLayerDraw> RenderScene::view_layers(XMMATRIX const& camera_view, XMMATRIX const* clip) const {
    std::vector<ViewLayerDraw> layers;
    layers.reserve(view_layers_.size());
    for (auto const row : view_layers_) {
        auto const& instance = instances_[row];
        auto const& bounds = instance.bounds;
        // Sorting is already on the host. Reject only triangles with
        // evaluated bounds, before per-layer depth copies and shading.
        if (clip && instance.mesh->topology == assets::MeshTopology::Triangles && !instance.mesh->deformation_active &&
            !in_view(bounds, *clip))
            continue;
        auto const center = XMVectorScale(XMVectorAdd(XMLoadFloat3(&bounds.min), XMLoadFloat3(&bounds.max)), 0.5F);
        auto const kind = !instance.material.alpha_blend ? ViewLayerKind::Refraction
                          : refractive(instance)         ? ViewLayerKind::BlendedRefraction
                                                         : ViewLayerKind::Blend;
        // Tajs cameras look along +Z. Preserve document order at equal depth.
        layers.push_back({.row = row, .depth = XMVectorGetZ(XMVector3TransformCoord(center, camera_view)), .kind = kind});
    }
    std::ranges::sort(
        layers, [](ViewLayerDraw const& a, ViewLayerDraw const& b) { return a.depth == b.depth ? a.row < b.row : a.depth > b.depth; });
    return layers;
}

struct RenderScene::LayerRanges {
    static constexpr unsigned  stride = 3U * 2048U;
    std::vector<scene::Bounds> boxes;
    std::atomic<bool>          ready{false};
};

RenderScene::LayerRanges const* RenderScene::ordered_ranges(std::shared_ptr<assets::MeshAsset const> const& source) const {
    constexpr auto stride = LayerRanges::stride;
    if (source->indices.size() < 4U * stride || source->deformation_active || source->topology != assets::MeshTopology::Triangles)
        return nullptr;
    auto& ticket = layer_ranges_[source.get()];
    if (ticket)
        return ticket->ready.load(std::memory_order_acquire) ? ticket.get() : nullptr;

    // Draw the full section until all immutable local bounds are published.
    // Queue pressure retries on demand. Abandoned jobs retain no scene or device.
    auto next = std::make_shared<LayerRanges>();
    next->boxes.resize((source->indices.size() + stride - 1) / stride);
    if (core::try_schedule(core::Priority::Background, [weak = std::weak_ptr(next), input = std::weak_ptr(source)]() noexcept {
            auto output = weak.lock();
            auto mesh = input.lock();
            if (!output || !mesh)
                return;
            auto const count = mesh->indices.size();
            size_t     first = 0;
            for (auto& box : output->boxes) {
                auto const end = std::min(first + LayerRanges::stride, count);
                auto       lo = XMLoadFloat3(&mesh->vertices[mesh->indices[first]].position), hi = lo;
                for (auto j = first + 1; j < end; ++j) {
                    auto const v = XMLoadFloat3(&mesh->vertices[mesh->indices[j]].position);
                    lo = XMVectorMin(lo, v);
                    hi = XMVectorMax(hi, v);
                }
                XMStoreFloat3(&box.min, lo);
                XMStoreFloat3(&box.max, hi);
                first = end;
            }
            output->ready.store(true, std::memory_order_release);
        }))
        ticket = std::move(next);
    return nullptr;
}

void RenderScene::draw_view_layer(ID3D12GraphicsCommandList& list, unsigned const row, PrimitivePipelines const& pipelines,
                                  XMMATRIX const* clip) const {
    auto const&                    instance = instances_.at(row);
    auto const&                    mesh = meshes_.at(instance.mesh.get());
    D3D12_VERTEX_BUFFER_VIEW const instance_view{.BufferLocation = instance_buffer_->GetGPUVirtualAddress(),
                                                 .SizeInBytes = static_cast<UINT>(instances_.size() * sizeof(InstanceData)),
                                                 .StrideInBytes = graphics::d3d_uint<sizeof(InstanceData)>()};
    list.IASetVertexBuffers(1U, 1U, &instance_view);
    bind_vertex_streams(list, *mesh);
    list.IASetIndexBuffer(&mesh->index_view);
    list.SetPipelineState(pipelines[static_cast<unsigned>(instance.mesh->topology)]);
    list.IASetPrimitiveTopology(primitive_topology(instance.mesh->topology));
    ++submissions_.bindings;
    auto const draw = [&](unsigned first, unsigned end) {
        ++submissions_.batches;
        ++submissions_.direct;
        list.DrawIndexedInstanced(end - first, 1U, mesh->first_index + first, mesh->base_vertex, row);
    };
    auto const& source = *instance.mesh;
    auto const  count = static_cast<unsigned>(source.indices.size());
    auto const* ranges = clip ? ordered_ranges(instance.mesh) : nullptr;
    if (ranges) {
        // Preserve the sorted section order and every surviving triangle's
        // source order. Spatially reordering blends changes compositing.
        constexpr auto stride = LayerRanges::stride;
        auto const     transform = XMLoadFloat4x4(&instance.transform) * *clip;
        unsigned       start = 0, cursor = 0;
        for (auto const& box : ranges->boxes) {
            unsigned const end = cursor + std::min(stride, count - cursor);
            if (!in_view(box, transform)) {
                if (start < cursor)
                    draw(start, cursor);
                start = end;
            }
            cursor = end;
        }
        if (start < count)
            draw(start, count);
    } else {
        draw(0, count);
    }
    list.IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
}

void RenderScene::draw_shadows(ID3D12GraphicsCommandList& list, unsigned view) const {
    if (view < culling_.shadow_count())
        draw_batches(list, batches_, {.indirect = true, .shadow = true, .view = view});
    else
        draw_batches(list, shadow_batches_, {.shadow = true});
}

void RenderScene::draw_batches(ID3D12GraphicsCommandList& list, std::span<CullingBatch const> const batches, DrawVisibility visibility,
                               bool const opaque_only, PrimitivePipelines const* pipelines, bool const nontriangles_only,
                               GeometryDrawCounts* recorded_draws) const {
    if (batches.empty()) {
        return;
    }
    D3D12_VERTEX_BUFFER_VIEW const instance_view{.BufferLocation = instance_buffer_->GetGPUVirtualAddress(),
                                                 .SizeInBytes = static_cast<UINT>(instances_.size() * sizeof(InstanceData)),
                                                 .StrideInBytes = graphics::d3d_uint<sizeof(InstanceData)>()};
    list.IASetVertexBuffers(1U, 1U, &instance_view);
    std::uint64_t bound_pool = 0;
    for (unsigned index = 0U; index < batches.size(); ++index) {
        auto const& batch = batches[index];
        auto const& instance = instances_[batch.first];
        bool const  triangles = instance.mesh->topology == assets::MeshTopology::Triangles;
        if ((!pipelines && !triangles) || (nontriangles_only && triangles))
            continue;
        // An unmerged batch has one camera role by construction. Reject
        // before the direct singleton fallback can bypass the GPU role test.
        // Pooled submissions can mix roles, and instanced rows can differ
        // in shadow participation even when the mesh is shared.
        if (!visibility.shadow && !records_.rows()[batch.first].readers.camera && (!visibility.indirect || batch.submission_span == 1))
            continue;
        if (visibility.shadow && visibility.indirect && batch.submission_span == 1 && batch.count == 1 &&
            !records_.rows()[batch.first].readers.caster)
            continue;
        if (opaque_only && view_layer(instance)) {
            continue;
        }
        // A per-mesh counter fetch and ExecuteIndirect cost more than a
        // small direct draw on RDNA1. Only bypass conservative frustum
        // rejection for isolated tiny meshes, never a shared command stream,
        // prediction, cluster, occlusion or shadow-caster filtering.
        bool const fallback = visibility.indirect && !visibility.shadow && direct_singletons_ && triangles && batch.submission_span == 1 &&
                              batch.command_count == 1 && batch.count == 1 && batch.index_count <= 96 &&
                              (!instance.mesh_clusters || instance.mesh_clusters->page_parent == ~0U);
        bool const indirect = visibility.indirect && !fallback;
        if (indirect && batch.submission_span == 0)
            continue;
        if (!batch.pool || batch.pool != bound_pool) {
            auto const& mesh = meshes_.at(instance.mesh.get());
            // Indirect shadow batches can include multiple ray-only rows.
            // These have no pool, so skipping cannot suppress adjacent draws.
            if (!mesh->vertices) {
                if (batch.pool || std::ranges::any_of(records_.rows().subspan(batch.first, batch.count),
                                                      [](auto const& row) { return row.readers.camera || row.readers.caster; }))
                    throw std::logic_error("Raster submission requires resident vertex and index streams.");
                continue;
            }
            bind_vertex_streams(list, *mesh);
            // Only the visibility ID pass and shadow maps use the
            // triangle-only overload. Resolve reads original attributes.
            bool const positions = !pipelines && mesh->coverage_view.SizeInBytes && position_coverage(instance);
            list.IASetIndexBuffer(positions ? &mesh->coverage_view : &mesh->index_view);
            if (pipelines)
                list.SetPipelineState((*pipelines)[static_cast<unsigned>(instance.mesh->topology)]);
            list.IASetPrimitiveTopology(primitive_topology(instance.mesh->topology));
            ++submissions_.bindings;
            bound_pool = batch.pool;
        }
        if (indirect) {
            culling_.draw(list, batch, visibility.shadow, visibility.view);
            submissions_.indirect += batch.block_count;
            submissions_.candidates += batch.submission_span * batch.count * batch.command_count;
            submissions_.batches += batch.submission_span;
            index += batch.submission_span - 1;
        } else {
            list.DrawIndexedInstanced(batch.index_count, batch.count, batch.first_index, batch.base_vertex, batch.first);
            ++submissions_.batches;
            ++submissions_.direct;
            submissions_.direct_fallbacks += fallback;
        }
        if (recorded_draws != nullptr) {
            auto const calls = indirect ? batch.block_count : 1U;
            switch (instance.mesh->topology) {
                case assets::MeshTopology::Triangles:
                    recorded_draws->triangles += calls;
                    break;
                case assets::MeshTopology::Lines:
                    recorded_draws->lines += calls;
                    break;
                case assets::MeshTopology::Points:
                    recorded_draws->points += calls;
                    break;
            }
            recorded_draws->indirect += indirect ? calls : 0U;
        }
    }
    list.IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
}
RenderScene::Footprints RenderScene::footprints() const {
    Footprints result;
    result.textures = material_textures_.footprints();
    for (auto const& [source, mesh] : meshes_) {
        if (!mesh->vertices)
            continue;
        auto const stride = mesh->vertex_view.StrideInBytes;
        auto const count = source->vertices.size();
        result.meshes.push_back({source->source_mesh_name, count, source->indices.size() / 3, stride,
                                 count * stride + (stride == vertex_prefix ? vertex_tail : 0), source->indices.size() * sizeof(unsigned),
                                 mesh->coverage_view.SizeInBytes});
    }
    std::ranges::sort(result.meshes,
                      [](auto const& a, auto const& b) { return a.vertex_bytes + a.index_bytes > b.vertex_bytes + b.index_bytes; });
    return result;
}
} // namespace tajs::renderer
