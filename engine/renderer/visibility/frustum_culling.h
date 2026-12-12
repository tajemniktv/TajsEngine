#pragma once

#include "engine/graphics/descriptors/descriptor_heap.h"
#include "engine/renderer/frame/frame_pipelines.h"

#include <d3d12.h>
#include <DirectXMath.h>
#include <wrl/client.h>

#include <array>
#include <filesystem>
#include <span>

namespace tajs::graphics {
class Device;
}

namespace tajs::renderer {
class DepthPyramid;
struct CullingBounds {
    DirectX::XMFLOAT3 min;
    DirectX::XMFLOAT3 max;
};

struct CullingBatch {
    unsigned first;
    unsigned count;
    unsigned index_count;
    unsigned first_command = 0;
    unsigned command_count = 1;
};

struct CullingCommand {
    unsigned first;
    unsigned count;
    unsigned index_count;
    unsigned source_first;
    unsigned first_index;
};

class FrustumCulling {
public:
    struct Publication {
        Microsoft::WRL::ComPtr<ID3D12Resource> bounds, batches, visible_instances, draw_arguments;
        unsigned                               stream_bytes = 0;
        unsigned                               input_bytes = 0;
        unsigned                               batch_count = 0;
        bool                                   resized = false;
    };

    FrustumCulling(graphics::Device& device, std::filesystem::path const& assets, unsigned instance_stride);
    PipelinePreparation poll_pipeline(FramePipelineWorker* worker, FramePlan const& plan, bool wait);
    void retry_pipeline() {
        scalar_.job.retry();
        wave_.job.retry();
    }

    // Commands write disjoint output ranges. Multiple commands for one mesh
    // can read the same source instances with distinct bounds and index ranges.
    Publication prepare(std::span<CullingBounds const> bounds, std::span<CullingCommand const> batches, std::size_t source_count);
    [[nodiscard]] std::array<ID3D12Resource*, 4> retired_resources(Publication const& publication) const;
    void publish(Publication publication);
    // The source enters/leaves VERTEX_AND_CONSTANT_BUFFER | PIXEL_SHADER_RESOURCE.
    // Optional current-frame depth augments frustum culling without changing stable order.
    void record(ID3D12GraphicsCommandList& list, DirectX::XMFLOAT4X4 const& view_projection, ID3D12Resource& instances,
                FrameOptions const& options, DepthPyramid const* depth = nullptr);
    [[nodiscard]] D3D12_VERTEX_BUFFER_VIEW vertex_view() const;
    void draw(ID3D12GraphicsCommandList& list, unsigned batch_index, unsigned command_count) const;
    // Explicit diagnostics only: submits one aggregate readback, never used by normal frames.
    [[nodiscard]] std::vector<unsigned> capture_counts();

private:
    using NativePipeline = Microsoft::WRL::ComPtr<ID3D12PipelineState>;
    struct Variant {
        PipelineJob<NativePipeline> job;
        NativePipeline              pipeline;
    };
    graphics::Device&                              device_;
    std::filesystem::path                          assets_;
    Variant                                        scalar_, wave_;
    graphics::DescriptorHeap                       null_depth_;
    unsigned                                       instance_stride_;
    unsigned                                       stream_bytes_ = 0;
    unsigned                                       input_bytes_ = 0;
    unsigned                                       batch_count_ = 0;
    bool                                           recorded_ = false;
    Microsoft::WRL::ComPtr<ID3D12RootSignature>    root_;
    Microsoft::WRL::ComPtr<ID3D12CommandSignature> signature_;
    Microsoft::WRL::ComPtr<ID3D12Resource>         bounds_;
    Microsoft::WRL::ComPtr<ID3D12Resource>         batches_;
    Microsoft::WRL::ComPtr<ID3D12Resource>         visible_instances_;
    Microsoft::WRL::ComPtr<ID3D12Resource>         draw_arguments_;
};
} // namespace tajs::renderer
