#include "engine/renderer/diagnostics/ray_counters.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"
#include <cstring>

namespace tajs::renderer {
namespace {
constexpr auto bytes = ray_counter_count * sizeof(std::uint32_t);
}
RayCounters::RayCounters(graphics::Device& device) {
    TAJS_PROFILE_SCOPE_CATEGORY("Ray.Diagnostics.Create", diagnostics::Category::Memory);
    counters_ = graphics::create_buffer(device.native(), bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON,
                                        L"Instrumented software ray counters", graphics::MemorySubsystem::Diagnostics,
                                        D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    zero_ = graphics::create_buffer(device.native(), bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                    L"Instrumented ray counter reset", graphics::MemorySubsystem::Diagnostics);
    readback_ = graphics::create_buffer(device.native(), bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST,
                                        L"Instrumented ray counter readback", graphics::MemorySubsystem::Diagnostics);
    void*                 data = nullptr;
    constexpr D3D12_RANGE no_read{0, 0};
    graphics::check(zero_->Map(0, &no_read, &data), "Map ray counter reset");
    std::memset(data, 0, bytes);
    constexpr D3D12_RANGE written{0, bytes};
    zero_->Unmap(0, &written);
}
void RayCounters::begin(ID3D12GraphicsCommandList& list) const {
    graphics::Device::transition(list, *counters_.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    list.CopyBufferRegion(counters_.Get(), 0, zero_.Get(), 0, bytes);
    graphics::Device::transition(list, *counters_.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
}
void RayCounters::resolve(ID3D12GraphicsCommandList& list) const {
    graphics::Device::transition(list, *counters_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list.CopyBufferRegion(readback_.Get(), 0, counters_.Get(), 0, bytes);
    graphics::Device::transition(list, *counters_.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
}
RayCounterResult RayCounters::read() const {
    RayCounterResult result;
    result.requested = true;
    result.instrumented = true;
    void*                 data = nullptr;
    constexpr D3D12_RANGE range{0, bytes};
    graphics::check(readback_->Map(0, &range, &data), "Map completed ray counters");
    std::memcpy(result.values.data(), data, bytes);
    constexpr D3D12_RANGE no_write{0, 0};
    readback_->Unmap(0, &no_write);
    result.overflow = result.values.back() != 0;
    result.status = result.overflow ? diagnostics::Status::Error : diagnostics::Status::Valid;
    return result;
}
} // namespace tajs::renderer
