#include "engine/renderer/geometry/render_scene.h"
#include "engine/core/log.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/memory/hdr_texture.h"
#include "engine/graphics/memory/static_upload.h"
#include "engine/graphics/resources/resource.h"
#include "engine/renderer/frame/frame_layout.h"
#include "engine/renderer/shadows/shadow_system.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

namespace tajs::renderer
    {
    namespace
        {
        using namespace DirectX;
        using namespace frame_layout;
        using graphics::Device;
        using Microsoft::WRL::ComPtr;

        std::array <graphics::StaticBufferUpload, 2U> mesh_uploads(
                std::span <Vertex const> const  vertices,
                std::span <std::uint32_t const> const indices
                )
            {
            auto const vertex_bytes = std::as_bytes(vertices);
            auto const index_bytes  = std::as_bytes(indices);
            if (vertex_bytes . size() > std::numeric_limits <UINT>::max() || index_bytes . size() > std::numeric_limits <UINT>::max())
                {
                throw std::length_error("A mesh exceeds the D3D12 vertex or index view limit.");
                }
            return {
                    {
                    {.bytes = vertex_bytes, .final_state = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER, .name = L"Mesh vertices"},
                    {.bytes = index_bytes, .final_state = D3D12_RESOURCE_STATE_INDEX_BUFFER, .name = L"Mesh indices"}
                    }
                    };
            }

        bool same_mesh(SceneInstance const & left, SceneInstance const & right)
            {
            return left . mesh == right . mesh;
            }

        bool same_geometry(SceneInstance const & left, SceneInstance const & right)
            {
            static_assert(sizeof(XMFLOAT4X4) == 16U * sizeof(float));
            static_assert(sizeof(scene::Bounds) == 6U * sizeof(float));
            return same_mesh(left, right) &&
                   std::ranges::equal(std::as_bytes(std::span(&left . transform, 1U)), std::as_bytes(std::span(&right . transform, 1U))) &&
                   std::ranges::equal(std::as_bytes(std::span(&left . bounds, 1U)), std::as_bytes(std::span(&right . bounds, 1U)));
            }

        std::uint32_t sidedness(SceneInstance const & instance)
            {
            // Mode 2 uses the geometry's outward normals on both sides.
            return instance . authored_outward_normals ? 2U : (instance . material . double_sided ? 1U : 0U);
            }

        bool same_shadow_caster(SceneInstance const & left, SceneInstance const & right)
            {
            if (left . casts_shadows != right . casts_shadows)
                {
                return false;
                }
            if (!left . casts_shadows)
                {
                return true;
                }
            auto const & a = left . material;
            auto const & b = right . material;
            return same_geometry(left, right) && sidedness(left) == sidedness(right) && a . alpha_cutoff == b . alpha_cutoff &&
                   (a . alpha_cutoff == 0.0F || (a . opacity == b . opacity && a . base_color_texture == b . base_color_texture));
            }

        std::vector <CullingBatch> caster_batches(
                std::span <CullingBatch const> const batches,
                std::span <SceneInstance const> const sections
                )
            {
            std::vector <CullingBatch> result;
            result . reserve(batches . size());
            for (auto const & batch : batches)
                {
                auto const end    = batch . first + batch . count;
                auto       cursor = batch . first;
                while (cursor < end)
                    {
                    while (cursor < end && !sections[cursor] . casts_shadows)
                        {
                        ++cursor;
                        }
                    auto const first = cursor;
                    while (cursor < end && sections[cursor] . casts_shadows)
                        {
                        ++cursor;
                        }
                    if (cursor != first)
                        {
                        result . push_back({.first = first, .count = cursor - first, .index_count = batch . index_count});
                        }
                    }
                }
            return result;
            }

        bool same_instance_data(InstanceData const & left, InstanceData const & right)
            {
            static_assert(sizeof(InstanceData) == 160U + sizeof(GpuMaterialLayers));
            return std::ranges::equal(std::as_bytes(std::span(&left, 1U)), std::as_bytes(std::span(&right, 1U)));
            }

        bool same_surface(SceneInstance const & left, SceneInstance const & right)
            {
            return left . id == right . id && left . primitive == right . primitive && same_mesh(left, right);
            }

        bool same_gpu_material(InstanceData const & left, InstanceData const & right)
            {
            constexpr auto start = offsetof(InstanceData, color_opacity);
            return std::ranges::equal(
                                      std::as_bytes(std::span(&left, 1U)) . subspan(start),
                                      std::as_bytes(std::span(&right, 1U)) . subspan(start)
                                     );
            }

        struct GpuSurfaceInstance
            {
            XMFLOAT4X4                    previous_transform;
            std::array <std::uint32_t, 2U> entity_id;
            std::uint32_t                 has_previous;
            std::uint32_t                 padding = 0U;
            };

        static_assert(sizeof(GpuSurfaceInstance) == 80U);
        static_assert(offsetof(InstanceData, color_opacity) == 88U);

        InstanceData gpu_instance(SceneInstance const & instance, MaterialTextures::Publication const & textures, unsigned row)
            {
            using graphics::TextureColorSpace;
            InstanceData data{};
            auto const   transform   = XMLoadFloat4x4(&instance . transform);
            auto const   determinant = XMVectorGetX(XMMatrixDeterminant(transform));
            if (!std::isfinite(determinant) || std::abs(determinant) < 1e-20F)
                {
                throw std::invalid_argument("A mesh instance has a singular transform.");
                }
            auto const inverse_transpose = XMMatrixTranspose(XMMatrixInverse(nullptr, transform));
            for (unsigned i = 0U; i < 3U; ++i)
                {
                XMStoreFloat3(&data . axes[i], transform . r[i]);
                XMStoreFloat3(&data . normal_axes[i], inverse_transpose . r[i]);
                }
            auto const & m                = instance . material;
            data . origin                 = {instance . transform . _41, instance . transform . _42, instance . transform . _43};
            data . source_row_orientation = row | (determinant < 0.0F ? 0x8000'0000U : 0U);
            data . color_opacity          = {m . base_color . x, m . base_color . y, m . base_color . z, m . opacity};
            data . material_factors       = {m . roughness, m . metallic, m . normal_scale, m . occlusion_strength};
            data . emission_cutoff        = {m . emission . x, m . emission . y, m . emission . z, m . alpha_cutoff};
            data . textures               = {
                    textures . binding(m . base_color_texture, TextureColorSpace::Srgb),
                    textures . binding(m . metallic_roughness_texture, TextureColorSpace::Linear),
                    textures . binding(m . normal_texture, TextureColorSpace::Linear),
                    textures . binding(m . occlusion_texture, TextureColorSpace::Linear),
                    textures . binding(m . emissive_texture, TextureColorSpace::Srgb)
                    };
            data . double_sided    = sidedness(instance);
            auto const dielectric  = m . specular_color;
            auto const sheen       = m . sheen_color;
            auto const attenuation = m . attenuation_color;
            auto const diffuse     = m . diffuse_transmission_color;
            data . layers          = {
                    .dielectric = {dielectric . x, dielectric . y, dielectric . z, m . index_of_refraction},
                    .coat = {m . specular_factor, m . coat, m . coat_roughness, m . coat_normal_scale},
                    .sheen = {sheen . x, sheen . y, sheen . z, m . sheen_roughness},
                    .transmission = {m . transmission, m . thickness_m, m . attenuation_distance_m, m . dispersion},
                    .attenuation = {attenuation . x, attenuation . y, attenuation . z, m . diffuse_transmission},
                    .diffuse_transmission = {diffuse . x, diffuse . y, diffuse . z, m . unlit ? 1.0F : 0.0F},
                    .maps = {
                    textures . binding(m . specular_texture, TextureColorSpace::Linear),
                    textures . binding(m . specular_color_texture, TextureColorSpace::Srgb),
                    textures . binding(m . coat_texture, TextureColorSpace::Linear),
                    textures . binding(m . coat_roughness_texture, TextureColorSpace::Linear),
                    textures . binding(m . coat_normal_texture, TextureColorSpace::Linear),
                    textures . binding(m . sheen_color_texture, TextureColorSpace::Srgb),
                    textures . binding(m . sheen_roughness_texture, TextureColorSpace::Linear),
                    textures . binding(m . transmission_texture, TextureColorSpace::Linear),
                    textures . binding(m . thickness_texture, TextureColorSpace::Linear),
                    textures . binding(m . diffuse_transmission_texture, TextureColorSpace::Linear),
                    textures . binding(m . diffuse_transmission_color_texture, TextureColorSpace::Srgb),
                    std::bit_cast <std::uint32_t>(m . thickness_m > 0.0F ? std::cbrt(std::abs(determinant)) : 1.0F)
                    },
                    };
            return data;
            }
        } // namespace

    RenderScene::RenderScene(
            Device &                         graphics,
            std::filesystem::path const &    assets,
            graphics::DescriptorHeap const & srvs,
            unsigned                         material_capacity
            )
        : graphics_(graphics),
          srvs_(srvs),
          material_textures_(graphics, srvs, material_texture_srv, material_capacity),
          culling_(graphics, assets, graphics::d3d_uint <sizeof(InstanceData)>()),
          rays_(graphics, srvs)
        {
        auto &                          device = graphics . native();
        constexpr D3D12_SHADER_RESOURCE_VIEW_DESC null_environment{
                .Format                  = scene_color_format,
                .ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D,
                .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
                .Texture2D               = {.MostDetailedMip = 0U, .MipLevels = 1U, .PlaneSlice = 0U, .ResourceMinLODClamp = 0.0F}
                };
        device . CreateShaderResourceView(nullptr, &null_environment, srvs_ . cpu(environment_srv));
        structured_view(device, nullptr, 1U, graphics::d3d_uint <sizeof(AnalyticLight)>(), srvs_ . cpu(lights_srv));
        structured_view(device, nullptr, 1U, graphics::d3d_uint <sizeof(XMFLOAT4X4)>(), srvs_ . cpu(local_matrices_srv));
        core::log_format(core::LogLevel::Info, "renderer", "Render scene ready with {} material texture slots", material_capacity);
        }

    void RenderScene::cull(ID3D12GraphicsCommandList & list, XMFLOAT4X4 const & view_projection)
        {
        culling_ . record(list, view_projection, *instance_buffer_ . Get());
        }

    RenderScene::ResidentMesh RenderScene::resident_mesh(ComPtr <ID3D12Resource> vertices, ComPtr <ID3D12Resource> indices)
        {
        ResidentMesh mesh;
        mesh . vertices    = std::move(vertices);
        mesh . indices     = std::move(indices);
        mesh . vertex_view = {
                .BufferLocation = mesh . vertices -> GetGPUVirtualAddress(),
                .SizeInBytes = static_cast <UINT>(mesh . vertices -> GetDesc() . Width),
                .StrideInBytes = graphics::d3d_uint <sizeof(Vertex)>()
                };
        mesh . index_view = {
                .BufferLocation = mesh . indices -> GetGPUVirtualAddress(),
                .SizeInBytes = static_cast <UINT>(mesh . indices -> GetDesc() . Width),
                .Format = DXGI_FORMAT_R32_UINT
                };
        return mesh;
        }

    ScenePublication RenderScene::publish(scene::EvaluatedWorld world, bool ray_queries, ShadowSystem & shadows)
        {
        auto & sections = world . sections;
        if (sections . size() > std::numeric_limits <UINT>::max() / sizeof(InstanceData))
            {
            throw std::length_error("The scene exceeds the D3D12 instance view limit.");
            }
        MaterialTextures::validate_bindings(sections);
        auto       lights              = build_lights(world);
        auto const direction_to_light  = lights . front() . direction;
        auto       pending_environment = std::move(world . environment);
        scene::validate_environment(
                                    {
                                    .strength = pending_environment . strength,
                                    .yaw_degrees = pending_environment . yaw_degrees,
                                    .texture = pending_environment . texture
                                    }
                                   );
        bool const environment_changed        = environment_ != pending_environment;
        bool const environment_source_changed = environment_ . texture != pending_environment . texture ||
                                                environment_ . encoded != pending_environment . encoded;
        graphics::SampledTexture next_environment;
        if (pending_environment . texture && pending_environment . encoded == nullptr)
            {
            throw std::invalid_argument("Resolve the native environment texture before publishing the scene.");
            }
        if (environment_source_changed && pending_environment . encoded)
            {
            auto const image = platform::decode_radiance_hdr(*pending_environment . encoded);
            next_environment = graphics::upload_hdr_texture(graphics_, image, L"Scene HDR environment");
            }
        auto                                       local_shadow_views  = plan_local_shadow_matrices(lights, shadows . layer_budget());
        auto &                                     local_shadows       = shadows . local_maps();
        auto const                                 light_bytes         = std::as_bytes(std::span(lights));
        auto const                                 current_light_bytes = std::as_bytes(std::span(lights_));
        bool const                                 lights_changed      = !std::ranges::equal(light_bytes, current_light_bytes);
        SceneUploadStats                           stats;
        decltype(meshes_)                          new_meshes;
        std::vector <assets::MeshAsset const *>    new_mesh_sources;
        std::vector <graphics::StaticBufferUpload> mesh_requests;
        for (auto const & instance : sections)
            {
            auto const * source = instance . mesh . get();
            if (source == nullptr || source -> vertices . empty() || source -> indices . empty())
                {
                throw std::invalid_argument("An evaluated mesh section requires indexed geometry.");
                }
            if (new_meshes . contains(source))
                {
                continue;
                }
            if (auto const existing = meshes_ . find(source); existing != meshes_ . end())
                {
                static_cast <void>(new_meshes . emplace(source, existing -> second));
                continue;
                }
            if (source -> indices . size() % 3U != 0U || std::ranges::any_of(
                                                                           source -> indices,
                                                                           [&](auto index)
                                                                               {
                                                                               return index >= source -> vertices . size();
                                                                               }
                                                                          ))
                {
                throw std::invalid_argument("An evaluated mesh section has invalid triangle indices.");
                }
            static_cast <void>(new_meshes . try_emplace(source));
            new_mesh_sources . push_back(source);
            auto const requests = mesh_uploads(source -> vertices, source -> indices);
            static_cast <void>(mesh_requests . insert(mesh_requests . end(), requests . begin(), requests . end()));
            }
        auto mesh_buffers = graphics::upload_static_buffers(graphics_, mesh_requests);
        for (std::size_t index = 0U; index < new_mesh_sources . size(); ++index)
            {
            new_meshes . at(new_mesh_sources[index]) = resident_mesh(
                                                                     std::move(mesh_buffers[2U * index]),
                                                                     std::move(mesh_buffers[2U * index + 1U])
                                                                    );
            }
        stats . mesh_uploads            = static_cast <unsigned>(new_mesh_sources . size());
        stats . meshes_in_use           = static_cast <unsigned>(new_meshes . size());
        bool const geometry_changed     = !std::ranges::equal(instances_, sections, same_geometry);
        bool const casters_changed      = !std::ranges::equal(instances_, sections, same_shadow_caster);
        bool const caster_flags_changed = !std::ranges::equal(
                                                              instances_,
                                                              sections,
                                                              {},
                                                              &SceneInstance::casts_shadows,
                                                              &SceneInstance::casts_shadows
                                                             );
        std::vector <CullingBounds> culling_bounds;
        std::vector <CullingBatch>  batches;
        if (geometry_changed)
            {
            culling_bounds . reserve(sections . size());
            for (auto const & instance : sections)
                {
                culling_bounds . push_back({.min = instance . bounds . min, .max = instance . bounds . max});
                }
            std::size_t first = 0U;
            while (first < sections . size())
                {
                std::size_t  end      = first + 1U;
                auto const & instance = sections[first];
                while (end < sections . size() && same_mesh(instance, sections[end]))
                    {
                    ++end;
                    }
                auto const & mesh        = new_meshes . at(instance . mesh . get());
                auto const   index_count = static_cast <UINT>(mesh . index_view . SizeInBytes / sizeof(std::uint32_t));
                batches . push_back({.first = static_cast <unsigned>(first), .count = static_cast <unsigned>(end - first), .index_count = index_count});
                first = end;
                }
            }
        std::vector <CullingBatch> shadow_batches;
        if (geometry_changed || caster_flags_changed)
            {
            shadow_batches = caster_batches(geometry_changed ? batches : batches_, sections);
            }
        auto textures           = material_textures_ . prepare(sections);
        stats . texture_uploads = textures . uploads;
        std::vector <InstanceData> new_data;
        new_data . reserve(sections . size());
        for (unsigned i = 0U; i < sections . size(); ++i)
            {
            new_data . push_back(gpu_instance(sections[i], textures, i));
            }
        bool const surfaces_changed  = !std::ranges::equal(instances_, sections, same_surface);
        bool const materials_changed = !std::ranges::equal(instance_data_, new_data, same_gpu_material) || stats . texture_uploads != 0U;
        bool const temporal_changed  = surfaces_changed || materials_changed || lights_changed || environment_changed ||
                                      caster_flags_changed;

        bool const                     instance_count_changed = instances_ . size() != sections . size();
        std::vector <RayInstanceInput> placements;
        if (ray_queries)
            {
            placements . reserve(sections . size());
            for (auto const & instance : sections)
                {
                auto & mesh = new_meshes . at(instance . mesh . get());
                if (mesh . blas == nullptr)
                    {
                    mesh . blas = build_ray_blas(instance . mesh -> vertices, instance . mesh -> indices);
                    }
                placements . push_back({
                        .blas = mesh . blas,
                        .local_to_world = instance . transform,
                        .key = instance . id,
                        .casts_shadows = instance . casts_shadows
                        });
                }
            }

        struct InstanceUpdate
            {
            std::size_t first;
            std::size_t count;
            };
        std::vector <InstanceUpdate> updates;
        std::vector <InstanceData>   dirty_data;
        if (!instance_count_changed)
            {
            std::size_t first = 0U;
            while (first < instance_data_ . size())
                {
                if (same_instance_data(instance_data_[first], new_data[first]))
                    {
                    ++first;
                    continue;
                    }
                std::size_t end = first;
                do
                    {
                    dirty_data . push_back(new_data[end++]);
                    }
                while (end < instance_data_ . size() && !same_instance_data(instance_data_[end], new_data[end]));
                updates . push_back({.first = first, .count = end - first});
                first = end;
                }
            }
        auto const instance_bytes = instance_count_changed ? std::as_bytes(std::span(new_data)) : std::as_bytes(std::span(dirty_data));
        std::vector <graphics::StaticBufferUpload> uploads;
        if (instance_count_changed && !instance_bytes . empty())
            {
            uploads . push_back({.bytes = instance_bytes, .final_state = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER, .name = L"Scene instances"});
            }
        auto const light_buffer_index  = uploads . size();
        auto const local_shadow_bytes  = std::as_bytes(std::span(local_shadow_views));
        bool const has_local_views     = !local_shadow_views . empty();
        bool const local_views_changed = !std::ranges::equal(local_shadow_bytes, std::as_bytes(local_shadows . matrices()));
        if (lights_changed)
            {
            uploads . push_back({.bytes = light_bytes, .final_state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, .name = L"Scene lights"});
            if (has_local_views)
                {
                uploads . push_back({.bytes = local_shadow_bytes, .final_state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, .name = L"Local shadow matrices"});
                }
            }
        auto const                            ray_buffer_start = uploads . size();
        std::optional <RayScene::Publication> ray_publication;
        if (ray_queries)
            {
            ray_publication = rays_ . prepare(placements, new_data, uploads, stats);
            }
        auto buffers = graphics::upload_static_buffers(graphics_, uploads);
        std::optional <LocalShadowMaps> pending_atlas;
        bool const local_storage_changed = std::max(1U, static_cast <unsigned>(local_shadow_views . size())) != local_shadows . layers();
        if (local_storage_changed)
            {
            static_cast <void>(pending_atlas . emplace(graphics_, std::exchange(local_shadow_views, {})));
            }
        std::optional <FrustumCulling::Publication> culling_publication;
        if (geometry_changed)
            {
            culling_publication = culling_ . prepare(culling_bounds, batches);
            }
        std::optional <decltype(previous_surfaces_)> still_present;
        if (surfaces_changed && !previous_surfaces_ . empty())
            {
            // A removal or mesh replacement between draws breaks correspondence even if the old ID returns.
            static_cast <void>(still_present . emplace());
            for (auto const & instance : sections)
                {
                SurfaceKey const key{.entity = instance . id, .primitive = instance . primitive};
                if (auto const found = previous_surfaces_ . find(key);
                    found != previous_surfaces_ . end() && found -> second . mesh == instance . mesh)
                    {
                    static_cast <void>(still_present -> emplace(key, found -> second));
                    }
                }
            }
        std::vector <ID3D12Resource *> retiring;
        if (instance_count_changed && instance_buffer_ != nullptr)
            {
            retiring . push_back(instance_buffer_ . Get());
            }
        if (environment_source_changed && environment_texture_ . resource != nullptr)
            {
            retiring . push_back(environment_texture_ . resource . Get());
            }
        for (auto const & [source, mesh] : meshes_)
            {
            if (!new_meshes . contains(source))
                {
                retiring . push_back(mesh . vertices . Get());
                retiring . push_back(mesh . indices . Get());
                }
            }
        if (lights_changed)
            {
            retiring . push_back(light_buffer_ . Get());
            retiring . push_back(local_shadow_matrices_ . Get());
            if (pending_atlas)
                {
                retiring . push_back(&local_shadows . resource());
                }
            }
        if (culling_publication)
            {
            auto const resources = culling_ . retired_resources(*culling_publication);
            static_cast <void>(retiring . insert(retiring . end(), resources . begin(), resources . end()));
            }
        material_textures_ . retiring_resources(textures, retiring);
        if (ray_publication)
            {
            rays_ . retiring_resources(*ray_publication, retiring);
            }
        graphics_ . defer_release(retiring);

        if (!updates . empty())
            {
            auto              dirty_upload = graphics_ . stage_upload(instance_bytes . size());
            constexpr D3D12_RANGE no_read{.Begin = 0U, .End = 0U};
            void *            mapped = nullptr;
            graphics::check(dirty_upload -> Map(0U, &no_read, &mapped), "Map instance upload arena");
            static_cast <void>(std::ranges::copy(instance_bytes, static_cast <std::byte *>(mapped)));
            D3D12_RANGE const written{.Begin = 0U, .End = instance_bytes . size()};
            dirty_upload -> Unmap(0U, &written);
            ID3D12Resource * references[] = {dirty_upload . Get(), instance_buffer_ . Get()};
            graphics_ . retain_upload_targets(references);
            auto &         list         = graphics_ . begin();
            constexpr auto vertex_state = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
            constexpr auto copy_state   = D3D12_RESOURCE_STATE_COPY_DEST;
            Device::transition(list, *instance_buffer_ . Get(), vertex_state, copy_state);
            std::size_t source_offset = 0U;
            for (auto const [first, count] : updates)
                {
                auto const length = count * sizeof(InstanceData);
                list . CopyBufferRegion(
                                        instance_buffer_ . Get(),
                                        first * sizeof(InstanceData),
                                        dirty_upload . Get(),
                                        source_offset,
                                        length
                                       );
                source_offset += length;
                }
            Device::transition(list, *instance_buffer_ . Get(), copy_state, vertex_state);
            graphics_ . submit(false, false);
            }
        if (instance_count_changed)
            {
            instance_buffer_ = instance_bytes . empty() ? ComPtr <ID3D12Resource>{} : std::move(buffers . front());
            }
        if (culling_publication)
            {
            culling_ . publish(std::move(*culling_publication));
            }
        stats . instance_bytes = instance_bytes . size();
        if (environment_source_changed)
            {
            environment_texture_ = std::move(next_environment);
            if (environment_texture_ . resource != nullptr)
                {
                environment_texture_ . write_srv(graphics_ . native(), srvs_ . cpu(environment_srv));
                }
            else
                {
                constexpr D3D12_SHADER_RESOURCE_VIEW_DESC view{
                        .Format                  = scene_color_format,
                        .ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D,
                        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
                        .Texture2D               = {.MostDetailedMip = 0U, .MipLevels = 1U, .PlaneSlice = 0U, .ResourceMinLODClamp = 0.0F}
                        };
                graphics_ . native() . CreateShaderResourceView(nullptr, &view, srvs_ . cpu(environment_srv));
                }
            }
        environment_                = std::move(pending_environment);
        bool const radiance_changed = geometry_changed || stats . instance_bytes != 0U || stats . texture_uploads != 0U ||
                                      lights_changed || environment_changed || caster_flags_changed;
        if (!ray_queries && (geometry_changed || surfaces_changed || stats . instance_bytes != 0U || caster_flags_changed))
            {
            rays_ . invalidate();
            }
        world_bounds_ = world . bounds;

        if (geometry_changed)
            {
            batches_ = std::move(batches);
            }
        if (geometry_changed || caster_flags_changed)
            {
            shadow_batches_ = std::move(shadow_batches);
            }
        material_textures_ . publish(std::move(textures));
        meshes_ = std::move(new_meshes);
        if (lights_changed)
            {
            if (pending_atlas)
                {
                local_shadows . swap_storage(*pending_atlas);
                }
            else
                {
                local_shadows . publish(std::move(local_shadow_views));
                }
            light_buffer_ = std::move(buffers[light_buffer_index]);
            structured_view(
                            graphics_ . native(),
                            light_buffer_ . Get(),
                            static_cast <unsigned>(lights . size()),
                            graphics::d3d_uint <sizeof(AnalyticLight)>(),
                            srvs_ . cpu(lights_srv)
                           );
            local_shadow_matrices_ = has_local_views ? std::move(buffers[light_buffer_index + 1U]) : ComPtr <ID3D12Resource>{};
            structured_view(
                            graphics_ . native(),
                            local_shadow_matrices_ . Get(),
                            std::max(1U, static_cast <unsigned>(local_shadows . matrices() . size())),
                            graphics::d3d_uint <sizeof(XMFLOAT4X4)>(),
                            srvs_ . cpu(local_matrices_srv)
                           );
            local_shadows . write_srv(srvs_ . cpu(local_depth_srv));
            lights_ = std::move(lights);
            }
        if (geometry_changed || surfaces_changed)
            {
            ++surface_revision_;
            }
        if (still_present)
            {
            previous_surfaces_ . swap(*still_present);
            }
        instances_     = std::move(sections);
        instance_data_ = std::move(new_data);
        if (ray_publication)
            {
            rays_ . publish(std::move(*ray_publication), std::span(buffers) . subspan(ray_buffer_start));
            }

        shadows . publish(
                          world_bounds_,
                          direction_to_light,
                          world . camera . near_distance_m,
                          casters_changed,
                          local_views_changed || (lights_changed && local_storage_changed)
                         );
        return {.stats = stats, .radiance_changed = radiance_changed, .temporal_changed = temporal_changed};
        }

    D3D12_GPU_VIRTUAL_ADDRESS RenderScene::surface_instances(unsigned const frame_slot)
        {
        auto & slot = surface_slots_ . at(frame_slot);
        if (slot . current_revision == surface_revision_ && slot . previous_revision == previous_surface_revision_)
            {
            return slot . buffer -> GetGPUVirtualAddress();
            }

        // Bind a real buffer even for an empty scene; no vertex shader reads that placeholder record.
        auto const record_count = std::max <std::uint64_t>(1U, instances_ . size());
        auto const bytes        = record_count * sizeof(GpuSurfaceInstance);
        if (bytes > slot . capacity)
            {
            auto const capacity = std::bit_ceil(record_count) * sizeof(GpuSurfaceInstance);
            slot . buffer       = graphics::create_buffer(
                                                    graphics_ . native(),
                                                    capacity,
                                                    D3D12_HEAP_TYPE_UPLOAD,
                                                    D3D12_RESOURCE_STATE_GENERIC_READ,
                                                    L"View surface instances"
                                                   );
            slot . capacity = capacity;
            }

        constexpr D3D12_RANGE no_read{.Begin = 0U, .End = 0U};
        void *            mapped = nullptr;
        graphics::check(slot . buffer -> Map(0U, &no_read, &mapped), "Map view surface instances");
        auto * records = static_cast <GpuSurfaceInstance *>(mapped);
        if (instances_ . empty())
            {
            records[0] = {};
            }
        for (std::size_t i = 0U; i < instances_ . size(); ++i)
            {
            auto const & instance     = instances_[i];
            auto const   previous     = previous_surfaces_ . find({.entity = instance . id, .primitive = instance . primitive});
            bool const   has_previous = previous != previous_surfaces_ . end();
            records[i]                = {
                    .previous_transform = has_previous ? previous -> second . transform : instance . transform,
                    .entity_id = {static_cast <std::uint32_t>(instance . id), static_cast <std::uint32_t>(instance . id >> 32)},
                    .has_previous = has_previous ? 1U : 0U
                    };
            }
        D3D12_RANGE const written{.Begin = 0U, .End = bytes};
        slot . buffer -> Unmap(0U, &written);
        slot . current_revision  = surface_revision_;
        slot . previous_revision = previous_surface_revision_;
        return slot . buffer -> GetGPUVirtualAddress();
        }

    void RenderScene::finish_surface_frame()
        {
        if (previous_surface_revision_ == surface_revision_)
            {
            return;
            }
        decltype(previous_surfaces_) next;
        next . reserve(instances_ . size());
        for (auto const & instance : instances_)
            {
            if (instance . id != 0U)
                {
                static_cast <void>(next . emplace(SurfaceKey{.entity = instance . id, .primitive = instance . primitive}, PreviousSurface{
                        .mesh = instance . mesh,
                        .transform = instance . transform
                        }));
                }
            }
        previous_surfaces_         = std::move(next);
        previous_surface_revision_ = surface_revision_;
        }

    void RenderScene::reset_surface_history()
        {
        previous_surfaces_ . clear();
        previous_surface_revision_ = 0U;
        }

    void RenderScene::draw(ID3D12GraphicsCommandList & list, bool const use_culling) const
        {
        draw_batches(list, batches_, use_culling);
        }

    void RenderScene::draw_shadows(ID3D12GraphicsCommandList & list) const
        {
        draw_batches(list, shadow_batches_, false);
        }

    void RenderScene::draw_batches(ID3D12GraphicsCommandList & list, std::span <CullingBatch const> const batches, bool const use_culling) const
        {
        if (batches . empty())
            {
            return;
            }
        D3D12_VERTEX_BUFFER_VIEW const instance_view = use_culling ?
                                                           culling_ . vertex_view() :
                                                           D3D12_VERTEX_BUFFER_VIEW{
                                                           .BufferLocation = instance_buffer_ -> GetGPUVirtualAddress(),
                                                           .SizeInBytes = static_cast <UINT>(instances_ . size() * sizeof(InstanceData)),
                .StrideInBytes = graphics::d3d_uint <sizeof(InstanceData)>()
                                                           };
        list . IASetVertexBuffers(1U, 1U, &instance_view);
        for (unsigned index = 0U; index < batches . size(); ++index)
            {
            auto const & batch    = batches[index];
            auto const & instance = instances_[batch . first];
            auto const & mesh     = meshes_ . at(instance . mesh . get());
            list . IASetVertexBuffers(0U, 1U, &mesh . vertex_view);
            list . IASetIndexBuffer(&mesh . index_view);
            if (use_culling)
                {
                culling_ . draw(list, index);
                }
            else
                {
                list . DrawIndexedInstanced(batch . index_count, batch . count, 0U, 0, batch . first);
                }
            }
        }
    } // namespace tajs::renderer
