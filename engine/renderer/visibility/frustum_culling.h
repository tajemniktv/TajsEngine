#pragma once

#include <DirectXMath.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <filesystem>
#include <span>

namespace tajs::graphics
    {
    class Device;
    }

namespace tajs::renderer
    {
    struct CullingBounds
        {
        DirectX::XMFLOAT3 min;
        DirectX::XMFLOAT3 max;
        };

    struct CullingBatch
        {
        unsigned first;
        unsigned count;
        unsigned index_count;
        };

    class FrustumCulling
        {
        public:
            struct Publication
                {
                Microsoft::WRL::ComPtr <ID3D12Resource> bounds, batches, visible_instances, draw_arguments;
                unsigned                                stream_bytes = 0;
                unsigned                                batch_count  = 0;
                bool                                    resized      = false;
                };

            FrustumCulling(graphics::Device & device, const std::filesystem::path & assets, unsigned instance_stride);

            // Publish contiguous ranges covering the instance stream before beginning a frame.
            Publication prepare(std::span <const CullingBounds> bounds, std::span <const CullingBatch> batches);
            std::array <ID3D12Resource *, 4> retired_resources(const Publication & publication) const;
            void publish(Publication publication);
            // The input enters and leaves in VERTEX_AND_CONSTANT_BUFFER state. Record once per view before drawing.
            void record(ID3D12GraphicsCommandList & list, const DirectX::XMFLOAT4X4 & view_projection, ID3D12Resource & instances);
            D3D12_VERTEX_BUFFER_VIEW vertex_view() const;
            void draw(ID3D12GraphicsCommandList & list, unsigned batch_index) const;

        private:
            graphics::Device &                              device_;
            unsigned                                        instance_stride_;
            unsigned                                        stream_bytes_ = 0;
            unsigned                                        batch_count_  = 0;
            bool                                            recorded_     = false;
            Microsoft::WRL::ComPtr <ID3D12RootSignature>    root_;
            Microsoft::WRL::ComPtr <ID3D12PipelineState>    pipeline_;
            Microsoft::WRL::ComPtr <ID3D12CommandSignature> signature_;
            Microsoft::WRL::ComPtr <ID3D12Resource>         bounds_;
            Microsoft::WRL::ComPtr <ID3D12Resource>         batches_;
            Microsoft::WRL::ComPtr <ID3D12Resource>         visible_instances_;
            Microsoft::WRL::ComPtr <ID3D12Resource>         draw_arguments_;
        };
    } // namespace tajs::renderer
