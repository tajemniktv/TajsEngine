#include "engine/graphics/descriptors/descriptor_heap.h"

#include "engine/graphics/d3d12/device.h"

#include <stdexcept>

namespace tajs::graphics {

DescriptorHeap::DescriptorHeap(ID3D12Device &device, D3D12_DESCRIPTOR_HEAP_TYPE type, unsigned count,
                               D3D12_DESCRIPTOR_HEAP_FLAGS flags, const wchar_t *name)
    : count_(count), shader_visible_((flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) != 0) {
    if (!count) {
        throw std::invalid_argument("A descriptor heap must contain at least one slot.");
    }
    if (shader_visible_ && type != D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV &&
        type != D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER) {
        throw std::invalid_argument("Only resource and sampler descriptor heaps can be shader-visible.");
    }

    const D3D12_DESCRIPTOR_HEAP_DESC desc{.Type = type, .NumDescriptors = count, .Flags = flags};
    check(device.CreateDescriptorHeap(&desc, IID_PPV_ARGS(&heap_)), "Create descriptor heap");
    if (name) {
        check(heap_->SetName(name), "Name descriptor heap");
    }
    increment_ = device.GetDescriptorHandleIncrementSize(type);
    cpu_start_ = heap_->GetCPUDescriptorHandleForHeapStart();
    if (shader_visible_) {
        gpu_start_ = heap_->GetGPUDescriptorHandleForHeapStart();
    }
}

void DescriptorHeap::check_slot(unsigned slot) const {
    if (!heap_ || slot >= count_) {
        throw std::out_of_range("Descriptor slot is outside its heap.");
    }
}

D3D12_CPU_DESCRIPTOR_HANDLE DescriptorHeap::cpu(unsigned slot) const {
    check_slot(slot);
    return {cpu_start_.ptr + static_cast<SIZE_T>(slot) * increment_};
}

D3D12_GPU_DESCRIPTOR_HANDLE DescriptorHeap::gpu(unsigned slot) const {
    check_slot(slot);
    if (!shader_visible_) {
        throw std::logic_error("A CPU-only descriptor heap does not have GPU handles.");
    }
    return {gpu_start_.ptr + static_cast<UINT64>(slot) * increment_};
}

} // namespace tajs::graphics
