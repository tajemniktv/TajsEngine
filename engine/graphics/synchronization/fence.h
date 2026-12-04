#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <cstdint>

namespace tajs::graphics {

class Fence {
public:
    explicit Fence(ID3D12Device &device);
    ~Fence();
    Fence(const Fence &) = delete;
    Fence &operator=(const Fence &) = delete;

    void signal_and_wait(ID3D12CommandQueue &queue);

private:
    ID3D12Device &device_;
    Microsoft::WRL::ComPtr<ID3D12Fence> fence_;
    HANDLE event_ = nullptr;
    std::uint64_t value_ = 0;
};

} // namespace tajs::graphics
