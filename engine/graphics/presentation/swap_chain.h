#pragma once

#include "engine/graphics/descriptors/descriptor_heap.h"

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <array>
#include <memory>

namespace tajs::graphics
    {
    class SwapChain
        {
        public:
            SwapChain(ID3D12Device & device, IDXGIFactory2 & factory, ID3D12CommandQueue & queue, HWND window, DXGI_FORMAT format);
            SwapChain(SwapChain const &)             = delete;
            SwapChain & operator=(SwapChain const &) = delete;

            void                        resize(unsigned width, unsigned height);
            HANDLE                      frame_ready_event() const { return frame_ready_event_ . get(); }
            HRESULT                     present(bool vsync) const;
            ID3D12Resource &            back_buffer() const;
            D3D12_CPU_DESCRIPTOR_HANDLE back_buffer_rtv() const;
            bool                        needs_resize(unsigned width, unsigned height) const;
            SIZE                        size() const { return {.cx = static_cast <LONG>(width_), .cy = static_cast <LONG>(height_)}; }

        private:
            struct CloseEvent
                {
                void operator()(HANDLE const event) const noexcept { CloseHandle(event); }
                };

            void acquire_buffers(unsigned width, unsigned height);

            ID3D12Device &                                          device_;
            DXGI_FORMAT                                             format_;
            UINT                                                    flags_ = 0;
            Microsoft::WRL::ComPtr <IDXGISwapChain3>                swap_chain_;
            std::unique_ptr <void, CloseEvent>                      frame_ready_event_;
            std::array <Microsoft::WRL::ComPtr <ID3D12Resource>, 2> buffers_;
            DescriptorHeap                                          rtvs_;
            unsigned                                                width_  = 0;
            unsigned                                                height_ = 0;
        };
    } // namespace tajs::graphics
