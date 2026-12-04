#include "engine/graphics/presentation/swap_chain.h"

#include "engine/core/log.h"
#include "engine/graphics/d3d12/device.h"

#include <stdexcept>
#include <utility>

namespace tajs::graphics {

SwapChain::SwapChain(IDXGIFactory2 &factory, ID3D12CommandQueue &queue, HWND window, DXGI_FORMAT format)
    : format_(format) {
    Microsoft::WRL::ComPtr<IDXGIFactory5> presentation;
    BOOL tearing = FALSE;
    if (SUCCEEDED(factory.QueryInterface(IID_PPV_ARGS(&presentation))) &&
        SUCCEEDED(presentation->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing))) && tearing) {
        flags_ = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
    }
    constexpr UINT waitable = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    DXGI_SWAP_CHAIN_DESC1 desc{
        .Format = format_,
        .SampleDesc = {1, 0},
        .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT,
        .BufferCount = static_cast<UINT>(buffers_.size()),
        .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD,
        .Flags = flags_ | waitable
    };
    Microsoft::WRL::ComPtr<IDXGISwapChain1> swap_chain;
    HRESULT result = factory.CreateSwapChainForHwnd(&queue, window, &desc, nullptr, nullptr, &swap_chain);
    if (result == DXGI_ERROR_UNSUPPORTED || result == DXGI_ERROR_INVALID_CALL || result == E_INVALIDARG) {
        const HRESULT waitable_error = result;
        desc.Flags = flags_;
        result = factory.CreateSwapChainForHwnd(&queue, window, &desc, nullptr, nullptr, swap_chain.ReleaseAndGetAddressOf());
        if (SUCCEEDED(result)) {
            core::log_format(core::LogLevel::Warning, "d3d12", "Waitable presentation unavailable (HRESULT 0x{:08X}).",
                             static_cast<unsigned>(waitable_error));
        }
    }
    check(result, "Create viewer swap chain");
    flags_ = desc.Flags;
    check(factory.MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER), "Set window association");
    check(swap_chain.As(&swap_chain_), "Get the swap chain interface");
    if (flags_ & waitable) {
        check(swap_chain_->SetMaximumFrameLatency(1), "Limit the presentation queue");
        frame_ready_event_.reset(swap_chain_->GetFrameLatencyWaitableObject());
        if (!frame_ready_event_) {
            check(HRESULT_FROM_WIN32(ERROR_INVALID_HANDLE), "Get the swap chain frame-ready event");
        }
    }
    check(swap_chain_->GetDesc1(&desc), "Get swap chain dimensions");
    acquire_buffers(desc.Width, desc.Height);
}

void SwapChain::resize(unsigned width, unsigned height) {
    if (width == 0 || height == 0 || (width == width_ && height == height_)) {
        return;
    }
    // The Device only permits resize after command and present retirement.
    buffers_ = {};
    width_ = height_ = 0;
    check(swap_chain_->ResizeBuffers(static_cast<UINT>(buffers_.size()), width, height, format_, flags_), "Resize swap chain");
    acquire_buffers(width, height);
}

HRESULT SwapChain::present(bool vsync) const {
    const UINT flags = !vsync && (flags_ & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING) ? DXGI_PRESENT_ALLOW_TEARING : 0;
    return swap_chain_->Present(vsync ? 1U : 0U, flags);
}

ID3D12Resource &SwapChain::back_buffer() const {
    const auto &buffer = buffers_[swap_chain_->GetCurrentBackBufferIndex()];
    if (!buffer) {
        throw std::logic_error("The swap chain has no acquired back buffer.");
    }
    return *buffer.Get();
}

void SwapChain::acquire_buffers(unsigned width, unsigned height) {
    decltype(buffers_) acquired;
    for (unsigned index = 0; index < acquired.size(); ++index) {
        check(swap_chain_->GetBuffer(index, IID_PPV_ARGS(&acquired[index])), "Get swap chain buffer");
    }
    buffers_ = std::move(acquired);
    width_ = width;
    height_ = height;
}

} // namespace tajs::graphics
