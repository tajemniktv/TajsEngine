#pragma once

#include "engine/graphics/descriptors/descriptor_heap.h"
#include "engine/renderer/frame/frame_options.h"

namespace tajs::graphics
    {
    class Device;
    }

namespace tajs::renderer
    {
    class ViewHistory
        {
        public:
            ViewHistory(graphics::Device & graphics, const graphics::DescriptorHeap & rtvs, const graphics::DescriptorHeap & srvs)
                : graphics_(graphics),
                  rtvs_(rtvs),
                  srvs_(srvs) {}

            void              resize(unsigned width, unsigned height);
            void              invalidate_scene();
            void              scene_changed(bool reset_temporal);
            DirectX::XMMATRIX begin_temporal(
                    const DirectX::XMMATRIX & view,
                    const DirectX::XMMATRIX & projection,
                    const scene::Camera &     camera,
                    const FrameOptions &      options
                    );
            void begin_path(const DirectX::XMFLOAT4X4 & view_projection, const scene::Camera & camera, unsigned bounces);
            void finish_frame(
                    const DirectX::XMFLOAT4X4 & view_projection,
                    const FrameOptions &        options,
                    bool                        accumulated,
                    bool                        temporal
                    );
            unsigned                    path_samples() const { return path_samples_; }
            bool                        temporal_pending() const { return temporal_settle_ != 0; }
            bool                        temporal_valid() const { return temporal_frames_ != 0; }
            const DirectX::XMFLOAT4X4 & previous_view() const { return temporal_previous_view_; }

            void record_path(
                    ID3D12GraphicsCommandList & list,
                    const DirectX::XMMATRIX &   inverse_view,
                    ID3D12PipelineState &       pipeline
                    ) const;
            void             record_temporal(ID3D12GraphicsCommandList & list, ID3D12PipelineState & pipeline) const;
            unsigned         preview_srv(bool path, bool accumulate) const;
            ID3D12Resource * resolved_path() const;
            ID3D12Resource * resolved_temporal() const;

        private:
            void ensure_path_history();
            void ensure_temporal_history();

            graphics::Device &               graphics_;
            const graphics::DescriptorHeap & rtvs_, &    srvs_;
            unsigned                         width_ = 0, height_ = 0;

            struct TemporalHistory
                {
                Microsoft::WRL::ComPtr <ID3D12Resource> color, surface;
                };

            std::array <TemporalHistory, 2> temporal_history_;
            DirectX::XMFLOAT4X4             temporal_previous_view_{}, temporal_camera_{};
            FrameOptions                    temporal_inputs_{};
            unsigned                        temporal_frames_   = 0;
            unsigned                        temporal_settle_   = 0;
            bool                            temporal_resolved_ = false;
            float                           temporal_near_     = 0, temporal_far_ = 0;

            std::array <Microsoft::WRL::ComPtr <ID3D12Resource>, 2> path_history_;
            DirectX::XMFLOAT4X4                                     path_view_{};
            unsigned                                                path_samples_ = 0;
            unsigned                                                path_bounces_ = 0;
            float                                                   path_near_    = 0, path_far_ = 0;
        };
    } // namespace tajs::renderer
