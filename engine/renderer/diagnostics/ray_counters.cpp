#include "engine/renderer/diagnostics/ray_counters.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"
#include <cstring>
#include <stdexcept>

namespace tajs::renderer {
RayCounters::RayCounters(graphics::Device& device, unsigned mask_pixels)
    : DiagnosticBuffer(device, std::vector<std::byte>((ray_counter_count + mask_pixels) * sizeof(std::uint32_t))),
      mask_pixels_(mask_pixels) {}

DiagnosticBuffer::DiagnosticBuffer(graphics::Device& device, std::span<std::byte const> initial) : bytes_(initial.size()) {
    TAJS_PROFILE_SCOPE_CATEGORY("Renderer.Diagnostics.Create", diagnostics::Category::Memory);
    counters_ =
        graphics::create_buffer(device.native(), bytes_, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, L"Renderer diagnostic data",
                                graphics::MemorySubsystem::Diagnostics, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    initial_ = graphics::create_buffer(device.native(), bytes_, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                       L"Renderer diagnostic seed", graphics::MemorySubsystem::Diagnostics);
    readback_ = graphics::create_buffer(device.native(), bytes_, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST,
                                        L"Renderer diagnostic readback", graphics::MemorySubsystem::Diagnostics);
    void*                 data = nullptr;
    constexpr D3D12_RANGE no_read{0, 0};
    graphics::check(initial_->Map(0, &no_read, &data), "Map diagnostic seed");
    std::memcpy(data, initial.data(), bytes_);
    D3D12_RANGE const written{0, bytes_};
    initial_->Unmap(0, &written);
}
void DiagnosticBuffer::begin(ID3D12GraphicsCommandList& list) const {
    graphics::Device::transition(list, *counters_.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    list.CopyBufferRegion(counters_.Get(), 0, initial_.Get(), 0, bytes_);
    graphics::Device::transition(list, *counters_.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
}
void DiagnosticBuffer::resolve(ID3D12GraphicsCommandList& list) const {
    graphics::Device::transition(list, *counters_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list.CopyBufferRegion(readback_.Get(), 0, counters_.Get(), 0, bytes_);
    graphics::Device::transition(list, *counters_.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
}
void DiagnosticBuffer::read_into(std::span<std::byte> destination, std::span<std::byte> tail) const {
    if (destination.size() + tail.size() != bytes_) {
        throw std::invalid_argument("Diagnostic readback does not match the recorded layout.");
    }
    void*             data = nullptr;
    D3D12_RANGE const range{0, bytes_};
    graphics::check(readback_->Map(0, &range, &data), "Map completed diagnostic data");
    std::memcpy(destination.data(), data, destination.size());
    if (!tail.empty()) {
        std::memcpy(tail.data(), static_cast<std::byte*>(data) + destination.size(), tail.size());
    }
    constexpr D3D12_RANGE no_write{0, 0};
    readback_->Unmap(0, &no_write);
}

RayCounterResult RayCounters::read() const {
    RayCounterResult result;
    result.requested = true;
    result.instrumented = true;
    result.reflection_allocation.resize(mask_pixels_);
    read_into(std::as_writable_bytes(std::span(result.values)), std::as_writable_bytes(std::span(result.reflection_allocation)));
    result.overflow = result.values.back() != 0;
    result.status = result.overflow ? diagnostics::Status::Error : diagnostics::Status::Valid;
    return result;
}
} // namespace tajs::renderer
