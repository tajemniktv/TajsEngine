#pragma once

#include "engine/graphics/descriptors/descriptor_heap.h"
#include "engine/graphics/presentation/fsr_frame_generation.h"
#include "engine/graphics/diagnostics/presentation_record.h"
#include "engine/graphics/diagnostics/submission.h"

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <memory>

namespace tajs::graphics {
class SwapChain {
public:
    SwapChain(ID3D12Device& device, IDXGIFactory2& factory, ID3D12CommandQueue& queue, HWND window, DXGI_FORMAT format);
    ~SwapChain();
    SwapChain(SwapChain const&) = delete;
    SwapChain& operator=(SwapChain const&) = delete;

    HANDLE frame_ready_event() const { return frame_ready_event_.get(); }
    HRESULT present(bool vsync, SubmissionSnapshot const& submission = {});
    [[nodiscard]] PresentCall const& last_present_record() const { return last_present_; }
    [[nodiscard]] std::uint64_t diagnostics_id() const { return diagnostics_id_; }
    ID3D12Resource& back_buffer() const;
    D3D12_CPU_DESCRIPTOR_HANDLE back_buffer_rtv() const;
    bool needs_resize(unsigned width, unsigned height) const;
    SIZE size() const { return {.cx = static_cast<LONG>(width_), .cy = static_cast<LONG>(height_)}; }
    bool prepare_frame_generation(ID3D12GraphicsCommandList& commands, FrameGenerationInput const& input, RECT viewport);
    D3D12_CPU_DESCRIPTOR_HANDLE begin_frame_generation_ui(ID3D12GraphicsCommandList& commands);
    bool end_frame_generation_ui(ID3D12GraphicsCommandList& commands);
    void disable_frame_generation();
    void wait_for_presents();
    FrameGenerationStatus frame_generation_status() const;

private:
    friend class Device;
    void resize(unsigned width, unsigned height);
    std::uint64_t last_submission_ = 0;
    std::uint64_t diagnostics_id_ = diagnostics::next_id();
    std::uint64_t generation_ = 1;
    PresentCall   last_present_;

    struct CloseEvent {
        void operator()(HANDLE event) const noexcept { CloseHandle(event); }
    };

    void acquire_buffers(unsigned width, unsigned height);

    ID3D12Device&                                         device_;
    DXGI_FORMAT                                           format_;
    UINT                                                  flags_ = 0;
    Microsoft::WRL::ComPtr<IDXGISwapChain3>               swap_chain_;
    std::unique_ptr<void, CloseEvent>                     frame_ready_event_;
    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 2> buffers_;
    DescriptorHeap                                        rtvs_;
    unsigned                                              width_ = 0;
    unsigned                                              height_ = 0;
    std::unique_ptr<FsrFrameGeneration>                   frame_generation_;
    Microsoft::WRL::ComPtr<ID3D12Resource>                frame_generation_ui_;
    bool                                                  proxy_presentation_ = false;
    bool                                                  ui_recording_ = false;
};
} // namespace tajs::graphics
