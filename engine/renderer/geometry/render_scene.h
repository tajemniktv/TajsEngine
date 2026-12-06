#pragma once

#include "engine/graphics/commands/command_queue.h"
#include "engine/graphics/memory/texture_upload.h"
#include "engine/renderer/emitters/lights.h"
#include "engine/renderer/frame/frame_options.h"
#include "engine/renderer/materials/material_textures.h"
#include "engine/renderer/transport/ray_scene.h"
#include "engine/renderer/visibility/frustum_culling.h"

namespace tajs::renderer
    {
    class ShadowSystem;

    struct ScenePublication
        {
        SceneUploadStats stats;
        bool             radiance_changed = false;
        bool             temporal_changed = false;
        };

    class RenderScene
        {
        public:
            RenderScene(
                    graphics::Device &               graphics,
                    std::filesystem::path const &    assets,
                    graphics::DescriptorHeap const & srvs,
                    unsigned                         material_capacity
                    );
            ScenePublication                    publish(scene::EvaluatedWorld world, bool ray_queries, ShadowSystem & shadows);
            void                                cull(ID3D12GraphicsCommandList & list, DirectX::XMFLOAT4X4 const & view_projection);
            // Prepare after the command slot's fence has completed.
            D3D12_GPU_VIRTUAL_ADDRESS           surface_instances(unsigned frame_slot);
            void                                finish_surface_frame();
            void                                reset_surface_history();
            void                                draw(ID3D12GraphicsCommandList & list, bool use_culling) const;
            void                                draw_shadows(ID3D12GraphicsCommandList & list) const;
            [[nodiscard]] bool                                has_instances() const { return instance_buffer_ != nullptr; }
            [[nodiscard]] bool                                has_ray_geometry() const { return rays_ . has_geometry(); }
            [[nodiscard]] bool                                ray_ready() const { return rays_ . ready(); }
            [[nodiscard]] scene::Bounds const &               bounds() const { return world_bounds_; }
            [[nodiscard]] bool                                has_environment() const { return environment_texture_ . resource != nullptr; }
            [[nodiscard]] scene::EvaluatedEnvironment const & environment() const { return environment_; }

            [[nodiscard]] graphics::SampledTexture const * sampled_image(assets::ImageAsset const & image) const
                {
                return material_textures_ . sampled_image(image);
                }

        private:
            graphics::Device &                      graphics_;
            graphics::DescriptorHeap const &        srvs_;
            MaterialTextures                        material_textures_;
            FrustumCulling                          culling_;
            graphics::SampledTexture                environment_texture_;
            scene::EvaluatedEnvironment             environment_;
            scene::Bounds                           world_bounds_{};
            std::vector <AnalyticLight>             lights_;
            RayScene                                rays_;
            Microsoft::WRL::ComPtr <ID3D12Resource> light_buffer_, local_shadow_matrices_;

            struct ResidentMesh
                {
                std::shared_ptr <RayBlas const>         blas;
                Microsoft::WRL::ComPtr <ID3D12Resource> vertices, indices;
                D3D12_VERTEX_BUFFER_VIEW                vertex_view{};
                D3D12_INDEX_BUFFER_VIEW                 index_view{};
                };

            static ResidentMesh resident_mesh(
                    Microsoft::WRL::ComPtr <ID3D12Resource> vertices,
                    Microsoft::WRL::ComPtr <ID3D12Resource> indices
                    );
            void draw_batches(ID3D12GraphicsCommandList & list, std::span <CullingBatch const> batches, bool use_culling) const;
            std::unordered_map <assets::MeshAsset const *, ResidentMesh> meshes_;
            Microsoft::WRL::ComPtr <ID3D12Resource> instance_buffer_;
            std::vector <SceneInstance> instances_;
            std::vector <InstanceData> instance_data_;
            std::vector <CullingBatch> batches_;
            std::vector <CullingBatch> shadow_batches_;

            struct PreviousSurface
                {
                std::shared_ptr <assets::MeshAsset const> mesh;
                DirectX::XMFLOAT4X4                       transform;
                };

            struct SurfaceKey
                {
                scene::EntityId entity;
                unsigned        primitive;
                bool            operator==(SurfaceKey const &) const = default;
                };

            struct SurfaceKeyHash
                {
                std::size_t operator()(SurfaceKey const key) const noexcept
                    {
                    return std::hash <scene::EntityId>{}(key . entity ^ (std::uint64_t{key . primitive} << 32));
                    }
                };

            struct SurfaceSlot
                {
                Microsoft::WRL::ComPtr <ID3D12Resource> buffer;
                std::uint64_t                           capacity          = 0;
                std::uint64_t                           current_revision  = 0;
                std::uint64_t                           previous_revision = 0;
                };

            std::unordered_map <SurfaceKey, PreviousSurface, SurfaceKeyHash> previous_surfaces_;
            std::array <SurfaceSlot, graphics::CommandQueue::slot_count>     surface_slots_;
            std::uint64_t                                                    surface_revision_          = 1;
            std::uint64_t                                                    previous_surface_revision_ = 0;
        };
    } // namespace tajs::renderer
