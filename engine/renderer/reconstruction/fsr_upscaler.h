#pragma once

#include "engine/graphics/descriptors/descriptor_heap.h"
#include "engine/graphics/shaders/fsr_api.h"
#include "engine/renderer/frame/frame_options.h"
#include "engine/renderer/reconstruction/projection_jitter.h"
#include "engine/scene/document.h"

#include <chrono>
#include <filesystem>

namespace tajs::graphics {
class Device;
}

namespace tajs::renderer {
// Owns reconstruction history and the conversion of native surface products to
// the signed FSR provider's input contract. Configuration happens between lists.
class FsrUpscaler {
public:
    FsrUpscaler(graphics::Device& device, std::filesystem::path const& shaders, graphics::DescriptorHeap const& scene_views,
                unsigned output_descriptor);
    ~FsrUpscaler();
    bool prepare(unsigned width, unsigned height, scene::Camera const& camera, FrameOptions const& requested);
    DirectX::XMMATRIX begin(DirectX::XMMATRIX const& projection, scene::Camera const& camera, FrameOptions const& options);
    void record(ID3D12GraphicsCommandList& list, D3D12_GPU_VIRTUAL_ADDRESS frame_constants, ID3D12Resource& color, ID3D12Resource& depth,
                ID3D12Resource& motion, scene::Camera const& camera, FrameOptions const& options, std::uint64_t frame_id);
    void invalidate(bool reset = true);
    bool inputs_ready() const { return inputs_ready_; }
    bool active() const { return status_.effective_quality != 0U; }
    bool pending() const { return active() && settle_ != 0U; }
    UpscalingStatus const& status() const { return status_; }
    ID3D12Resource* output() const { return active() ? output_.Get() : nullptr; }
    ID3D12Resource* motion() const { return inputs_ready_ ? motion_.Get() : nullptr; }
    ID3D12Resource* depth() const { return inputs_ready_ ? depth_.Get() : nullptr; }
    DirectX::XMFLOAT2 jitter() const { return jitter_; }
    float frame_time_ms() const { return delta_ms_; }
    bool frame_reset() const { return last_reset_; }

private:
    void destroy_context();
    void create_pipeline();
    void create_targets();

    graphics::Device&                           device_;
    std::filesystem::path                       shaders_;
    graphics::DescriptorHeap const&             scene_views_;
    unsigned                                    output_descriptor_;
    graphics::DescriptorHeap                    views_;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> pipeline_;
    Microsoft::WRL::ComPtr<ID3D12Resource>      output_, motion_, depth_, reactive_;
    ffxContext                                  context_ = nullptr;
    UpscalingStatus                             status_;
    unsigned                                    configured_quality_ = 0, configured_width_ = 0, configured_height_ = 0;
    bool                                        configured_infinite_ = false;
    bool                                        failed_configuration_ = false;
    bool                                        inputs_ready_ = false;
    std::string                                 configuration_error_;
    unsigned                                    settle_ = 0, phase_ = 0;
    bool                                        reset_ = true, last_reset_ = true, have_view_ = false;
    DirectX::XMFLOAT2                           jitter_{};
    DirectX::XMFLOAT4X4                         stable_view_{};
    TemporalProjection                          previous_projection_{};
    FrameOptions                                previous_options_{};
    float                                       delta_ms_ = 16.666667F;
    std::chrono::steady_clock::time_point       last_frame_{};
};
} // namespace tajs::renderer
