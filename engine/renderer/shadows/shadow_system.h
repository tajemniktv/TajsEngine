#pragma once

#include "engine/renderer/shadows/local_shadow_maps.h"
#include "engine/scene/document.h"

namespace tajs::renderer
    {
    class RenderScene;

    class ShadowSystem
        {
        public:
            ShadowSystem(
                    graphics::Device &               graphics,
                    const graphics::DescriptorHeap & dsvs,
                    const graphics::DescriptorHeap & srvs
                    );

            unsigned                    layer_budget() const { return layer_budget_; }
            LocalShadowMaps &           local_maps() { return local_shadows_; }
            const DirectX::XMFLOAT4X4 & light_view_projection() const { return light_view_projection_; }
            const DirectX::XMFLOAT4 &   direction_to_light() const { return direction_to_light_; }
            bool                        directional_ready() const { return directional_ready_; }
            bool                        local_ready() const { return local_ready_; }
            bool                        has_local_views() const { return !local_shadows_ . matrices() . empty(); }

            void publish(
                    const scene::Bounds & bounds,
                    DirectX::XMFLOAT3     direction,
                    float                 clip_near,
                    bool                  casters_changed,
                    bool                  local_views_changed
                    );
            void finish_frame(bool directional, bool local);
            void record_directional(ID3D12GraphicsCommandList & list, const RenderScene & scene, ID3D12PipelineState & pipeline) const;
            void record_local(ID3D12GraphicsCommandList & list, const RenderScene & scene, ID3D12PipelineState & pipeline) const;

        private:
            const graphics::DescriptorHeap &        dsvs_;
            LocalShadowMaps                         local_shadows_;
            const unsigned                          layer_budget_;
            Microsoft::WRL::ComPtr <ID3D12Resource> shadow_;
            DirectX::XMFLOAT4X4                     light_view_projection_{};
            DirectX::XMFLOAT4                       direction_to_light_{};
            bool                                    directional_ready_ = false;
            bool                                    local_ready_       = false;
        };
    } // namespace tajs::renderer
