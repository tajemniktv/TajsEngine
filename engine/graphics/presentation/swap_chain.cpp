#include "engine/graphics/presentation/swap_chain.h"

#include "engine/core/log.h"
#include "engine/graphics/d3d12/device.h"

#include <stdexcept>
#include <utility>

namespace tajs::graphics
    {
    SwapChain::SwapChain(ID3D12Device & device, IDXGIFactory2 & factory, ID3D12CommandQueue & queue, HWND const window, DXGI_FORMAT const format)
        : device_(device),
          format_(format),
          rtvs_(device, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, static_cast <unsigned>(buffers_ . size()))
        {
        Microsoft::WRL::ComPtr <IDXGIFactory5> presentation;
        BOOL                                   tearing = FALSE;
        if (SUCCEEDED(factory . QueryInterface(IID_PPV_ARGS(&presentation))) &&
            SUCCEEDED(presentation -> CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, d3d_uint <sizeof(tearing)>())) &&
            tearing != FALSE)
            {
            flags_ = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
            }
        constexpr UINT        waitable = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
        DXGI_SWAP_CHAIN_DESC1 desc{
                .Width       = 0U,
                .Height      = 0U,
                .Format      = format_,
                .Stereo      = FALSE,
                .SampleDesc  = {.Count = 1U, .Quality = 0U},
                .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT,
                .BufferCount = static_cast <UINT>(buffers_ . size()),
                .Scaling     = DXGI_SCALING_STRETCH,
                .SwapEffect  = DXGI_SWAP_EFFECT_FLIP_DISCARD,
                .AlphaMode   = DXGI_ALPHA_MODE_UNSPECIFIED,
                .Flags       = flags_ | waitable
                };
        Microsoft::WRL::ComPtr <IDXGISwapChain1> swap_chain;
        HRESULT result = factory . CreateSwapChainForHwnd(&queue, window, &desc, nullptr, nullptr, &swap_chain);
        if (result == DXGI_ERROR_UNSUPPORTED || result == DXGI_ERROR_INVALID_CALL || result == E_INVALIDARG)
            {
            HRESULT const waitable_error = result;
            desc . Flags = flags_;
            result = factory . CreateSwapChainForHwnd(&queue, window, &desc, nullptr, nullptr, swap_chain . ReleaseAndGetAddressOf());
            if (SUCCEEDED(result))
                {
                core::log_format(
                                 core::LogLevel::Warning,
                                 "d3d12",
                                 "Waitable presentation unavailable (HRESULT 0x{:08X}).",
                                 static_cast <unsigned>(waitable_error)
                                );
                }
            }
        check(result, "Create window swap chain");
        flags_ = desc . Flags;
        check(factory . MakeWindowAssociation(window, d3d_uint <DXGI_MWA_NO_ALT_ENTER>()), "Set window association");
        check(swap_chain . As(&swap_chain_), "Get the swap chain interface");
        if ((flags_ & waitable) != 0U)
            {
            check(swap_chain_ -> SetMaximumFrameLatency(1U), "Limit the presentation queue");
            frame_ready_event_ . reset(swap_chain_ -> GetFrameLatencyWaitableObject());
            if (frame_ready_event_ == nullptr)
                {
                check(E_HANDLE, "Get the swap chain frame-ready event");
                }
            }
        check(swap_chain_ -> GetDesc1(&desc), "Get swap chain dimensions");
        acquire_buffers(desc . Width, desc . Height);
        }

    void SwapChain::resize(unsigned const width, unsigned const height)
        {
        if (!needs_resize(width, height))
            {
            return;
            }
        // The Device only permits resize after command and present retirement.
        buffers_ = {};
        width_   = 0U;
        height_  = 0U;
        check(swap_chain_ -> ResizeBuffers(static_cast <UINT>(buffers_ . size()), width, height, format_, flags_), "Resize swap chain");
        acquire_buffers(width, height);
        }

    bool SwapChain::needs_resize(unsigned const width, unsigned const height) const
        {
        return width != 0U && height != 0U && (width != width_ || height != height_);
        }

    HRESULT SwapChain::present(bool const vsync) const
        {
        constexpr UINT allow_tearing = static_cast <UINT>(DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING);
        UINT const flags = !vsync && (flags_ & allow_tearing) != 0U ? DXGI_PRESENT_ALLOW_TEARING : 0U;
        return swap_chain_ -> Present(vsync ? 1U : 0U, flags);
        }

    ID3D12Resource & SwapChain::back_buffer() const
        {
        auto const & buffer = buffers_[swap_chain_ -> GetCurrentBackBufferIndex()];
        if (buffer == nullptr)
            {
            throw std::logic_error("The swap chain has no acquired back buffer.");
            }
        return *buffer . Get();
        }

    D3D12_CPU_DESCRIPTOR_HANDLE SwapChain::back_buffer_rtv() const
        {
        return rtvs_ . cpu(swap_chain_ -> GetCurrentBackBufferIndex());
        }

    void SwapChain::acquire_buffers(unsigned const width, unsigned const height)
        {
        decltype(buffers_) acquired;
        for (unsigned index = 0U; index < acquired . size(); ++index)
            {
            check(swap_chain_ -> GetBuffer(index, IID_PPV_ARGS(&acquired[index])), "Get swap chain buffer");
            device_ . CreateRenderTargetView(acquired[index] . Get(), nullptr, rtvs_ . cpu(index));
            }
        buffers_ = std::move(acquired);
        width_   = width;
        height_  = height;
        }
    } // namespace tajs::graphics
