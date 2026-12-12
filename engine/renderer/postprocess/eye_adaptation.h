#pragma once

#include "engine/renderer/frame/frame_pipelines.h"

#include <chrono>

namespace tajs::renderer {
// One meter per view. Direct-queue ordering keeps state on the GPU even
// when several CPU frames are in flight.
class EyeAdaptation {
public:
    EyeAdaptation(graphics::Device& graphics, std::filesystem::path const& assets, graphics::DescriptorHeap const& srvs);
    PipelinePreparation poll_pipelines(FramePipelineWorker* worker, bool required, bool wait);
    void retry_pipelines() { job_.retry(); }
    void reset() { last_frame_ = {}; }
    // The resolved HDR texture enters and leaves as a pixel shader resource.
    void record(ID3D12GraphicsCommandList& list, ID3D12Resource& source, unsigned source_srv, FrameOptions const& options);

private:
    struct Pipelines {
        Microsoft::WRL::ComPtr<ID3D12RootSignature> root;
        Microsoft::WRL::ComPtr<ID3D12PipelineState> meter, adapt;
    };

    graphics::Device&                      graphics_;
    std::filesystem::path                  assets_;
    graphics::DescriptorHeap const&        srvs_;
    PipelineJob<Pipelines>                 job_;
    Pipelines                              pipelines_;
    Microsoft::WRL::ComPtr<ID3D12Resource> state_;
    std::chrono::steady_clock::time_point  last_frame_{};
    bool                                   recorded_ = false;
};
} // namespace tajs::renderer
