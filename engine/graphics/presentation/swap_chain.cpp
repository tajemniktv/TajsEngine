#include "engine/graphics/presentation/swap_chain.h"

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
    DXGI_SWAP_CHAIN_DESC1 desc{
        .Format = format_,
        .SampleDesc = {1, 0},
        .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT,
        .BufferCount = static_cast<UINT>(buffers_.size()),
        .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD,
        .Flags = flags_
    };
    Microsoft::WRL::ComPtr<IDXGISwapChain1> swap_chain;
    check(factory.CreateSwapChainForHwnd(&queue, window, &desc, nullptr, nullptr, &swap_chain), "Create viewer swap chain");
    check(factory.MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER), "Set window association");
    check(swap_chain.As(&swap_chain_), "Get the swap chain interface");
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
    const UINT flags = !vsync && flags_ ? DXGI_PRESENT_ALLOW_TEARING : 0;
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
