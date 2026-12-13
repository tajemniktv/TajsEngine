#pragma once

#include "engine/graphics/descriptors/descriptor_heap.h"
#include "engine/renderer/frame/frame_pipelines.h"

#include <array>
#include <filesystem>

namespace tajs::graphics {
class Device;
}

namespace tajs::renderer {
// Conservative standard-Z maximum depth. The power-of-two padding contains far
// depth, so odd viewport edges and empty pixels can never become occluders.
class DepthPyramid {
public:
    DepthPyramid(graphics::Device& graphics, std::filesystem::path const& assets);
    PipelinePreparation poll_pipelines(RenderResources& resources, bool required, bool wait);
    void retry_pipelines() { pipelines_.retry(); }
    // Release the previous view's scratch even if the new view disables occlusion.
    void reset();
    // Publish the current command slot's views before prediction or reduction.
    [[nodiscard]] bool prepare(ID3D12Resource& depth, unsigned width, unsigned height);
    // Input enters/leaves DEPTH_READ | PIXEL_SHADER_RESOURCE. Rebuilt from this
    // frame's coverage; no previous-camera reprojection or temporal holes.
    void record(ID3D12GraphicsCommandList& list, ID3D12Resource& depth);
    [[nodiscard]] ID3D12DescriptorHeap* heap() const { return views_.native(); }
    [[nodiscard]] D3D12_GPU_DESCRIPTOR_HANDLE view() const { return views_.gpu(1U); }
    [[nodiscard]] unsigned width() const { return width_; }
    [[nodiscard]] unsigned height() const { return height_; }
    [[nodiscard]] unsigned padded_width() const { return padded_width_; }
    [[nodiscard]] unsigned padded_height() const { return padded_height_; }
    [[nodiscard]] unsigned mip_count() const { return mip_count_; }

private:
    using NativePipelines = std::array<Microsoft::WRL::ComPtr<ID3D12PipelineState>, 2>;
    graphics::Device&                           graphics_;
    std::filesystem::path                       assets_;
    PipelineJob<NativePipelines>                pipelines_;
    graphics::DescriptorHeap                    views_;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> copy_, reduce_;
    Microsoft::WRL::ComPtr<ID3D12Resource>      depth_, pyramid_;
    unsigned                                    width_ = 0U, height_ = 0U, padded_width_ = 0U, padded_height_ = 0U, mip_count_ = 0U;
};
} // namespace tajs::renderer
