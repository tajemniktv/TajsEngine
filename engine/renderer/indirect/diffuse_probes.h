#pragma once

#include "engine/graphics/descriptors/descriptor_heap.h"
#include "engine/scene/document.h"

#include <array>

namespace tajs::graphics
    {
    class Device;
    }

namespace tajs::renderer
    {
    class DiffuseProbes
        {
        public:
            DiffuseProbes(graphics::Device & graphics, const graphics::DescriptorHeap & rtvs, const graphics::DescriptorHeap & srvs)
                : graphics_(graphics),
                  rtvs_(rtvs),
                  srvs_(srvs) {}

            void                                  prepare(const scene::Bounds & bounds, float requested_spacing, float radius);
            void                                  record(ID3D12GraphicsCommandList & list, ID3D12PipelineState & pipeline) const;
            void                                  invalidate() { valid_ = false; }
            void                                  finish_update() { valid_ = true; }
            bool                                  needs_update() const { return !valid_; }
            const DirectX::XMFLOAT4 &             origin_spacing() const { return probe_origin_spacing_; }
            const std::array <std::uint32_t, 3> & dimensions() const { return probe_dimensions_; }
            float                                 radius() const { return probe_radius_; }

        private:
            graphics::Device &                      graphics_;
            const graphics::DescriptorHeap &        rtvs_, & srvs_;
            Microsoft::WRL::ComPtr <ID3D12Resource> probe_atlas_;
            DirectX::XMFLOAT4                       probe_origin_spacing_{};
            std::array <std::uint32_t, 3>           probe_dimensions_{};
            float                                   probe_radius_ = 0;
            bool                                    valid_        = false;
        };
    } // namespace tajs::renderer
