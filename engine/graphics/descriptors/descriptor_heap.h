#pragma once

#include <d3d12.h>
#include <wrl/client.h>

namespace tajs::graphics {

class DescriptorHeap {
public:
    DescriptorHeap() = default;
    DescriptorHeap(ID3D12Device &device, D3D12_DESCRIPTOR_HEAP_TYPE type, unsigned count,
                   D3D12_DESCRIPTOR_HEAP_FLAGS flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE, const wchar_t *name = nullptr);
    DescriptorHeap(const DescriptorHeap &) = delete;
    DescriptorHeap &operator=(const DescriptorHeap &) = delete;
    DescriptorHeap(DescriptorHeap &&) noexcept = default;
    DescriptorHeap &operator=(DescriptorHeap &&) noexcept = default;

    ID3D12DescriptorHeap *native() const { return heap_.Get(); }
    D3D12_CPU_DESCRIPTOR_HANDLE cpu(unsigned slot) const;
    D3D12_GPU_DESCRIPTOR_HANDLE gpu(unsigned slot) const;

private:
    void check_slot(unsigned slot) const;

    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap_;
    D3D12_CPU_DESCRIPTOR_HANDLE cpu_start_{};
    D3D12_GPU_DESCRIPTOR_HANDLE gpu_start_{};
    unsigned count_ = 0;
    unsigned increment_ = 0;
    bool shader_visible_ = false;
};

} // namespace tajs::graphics
