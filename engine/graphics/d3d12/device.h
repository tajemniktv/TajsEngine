#pragma once

#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace tajs::graphics {

void check(HRESULT result, const char *operation);

class Device {
public:
    static constexpr DXGI_FORMAT color_format = DXGI_FORMAT_R8G8B8A8_UNORM;

    Device(HWND window, bool warp, bool validation);
    ~Device();
    Device(const Device &) = delete;
    Device &operator=(const Device &) = delete;

    ID3D12Device &native() const { return *device_.Get(); }
    ID3D12GraphicsCommandList &begin();
    void submit(bool present_frame = false);
    void resize_swap_chain(unsigned width, unsigned height);
    void copy_to_back_buffer(ID3D12Resource &image);

    Microsoft::WRL::ComPtr<ID3D12Resource> upload(std::span<const std::byte> bytes) const;
    std::vector<std::uint8_t> read_rgba(ID3D12Resource &image);

    static void transition(ID3D12GraphicsCommandList &list, ID3D12Resource &resource,
                           D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after);

private:
    Microsoft::WRL::ComPtr<ID3D12Resource> buffer(std::uint64_t size, D3D12_HEAP_TYPE heap,
                                                  D3D12_RESOURCE_STATES state) const;
    void validate() const;

    Microsoft::WRL::ComPtr<ID3D12Device> device_;
    Microsoft::WRL::ComPtr<ID3D12InfoQueue> info_;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue_;
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator_;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> list_;
    Microsoft::WRL::ComPtr<ID3D12Fence> fence_;
    Microsoft::WRL::ComPtr<IDXGISwapChain3> swap_chain_;
    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 2> back_buffers_;
    HANDLE fence_event_ = nullptr;
    std::uint64_t fence_value_ = 0;
    unsigned swap_width_ = 0;
    unsigned swap_height_ = 0;
};

} // namespace tajs::graphics
