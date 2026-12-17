#include "engine/graphics/diagnostics/gpu_timestamps.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"

#include <limits>
#include <stdexcept>

namespace tajs::graphics {
GpuTimestamps::GpuTimestamps(Device& graphics, unsigned const interval_count)
    : GpuTimestamps(graphics.native(), graphics.timestamp_frequency(), interval_count) {}

GpuTimestamps::GpuTimestamps(ID3D12Device& device, std::uint64_t frequency, unsigned interval_count, D3D12_QUERY_HEAP_TYPE type)
    : frequency_(frequency), count_(interval_count) {
    if (count_ == std::numeric_limits<unsigned>::max()) {
        throw std::invalid_argument("The GPU timestamp interval count exceeds the query heap limit.");
    }
    ++count_;
    D3D12_QUERY_HEAP_DESC const desc{.Type = type, .Count = count_, .NodeMask = 0U};
    check(device.CreateQueryHeap(&desc, IID_PPV_ARGS(&queries_)), "Create GPU timer query heap");
    readback_ = create_buffer(device, count_ * sizeof(std::uint64_t), D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST,
                              L"GPU pass timestamps", graphics::MemorySubsystem::Diagnostics);
}

void GpuTimestamps::stamp(ID3D12GraphicsCommandList& list, unsigned const slot) const {
    if (!enabled_)
        return;
    if (slot >= count_) {
        throw std::out_of_range("GPU timestamp index is out of range.");
    }
    list.EndQuery(queries_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, slot);
}

void GpuTimestamps::resolve(ID3D12GraphicsCommandList& list) const { resolve_prefix(list, count_); }
void GpuTimestamps::resolve_prefix(ID3D12GraphicsCommandList& list, unsigned count) const {
    if (!enabled_ || !count)
        return;
    if (count > count_)
        throw std::out_of_range("GPU timestamp resolve exceeds capacity.");
    list.ResolveQueryData(queries_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0U, count, readback_.Get(), 0U);
}

void GpuTimestamps::read(std::span<double> milliseconds, std::span<bool> available) const {
    if (milliseconds.size() != count_ - 1U || available.size() != milliseconds.size()) {
        throw std::invalid_argument("GPU timestamp output does not match the interval count.");
    }
    auto const result = read_result();
    for (unsigned index = 0; index < milliseconds.size(); ++index) {
        available[index] = result.intervals[index] == diagnostics::Status::Valid;
        milliseconds[index] = result.milliseconds[index];
    }
}

GpuTimestampResult GpuTimestamps::read_result(GpuClockCalibration calibration) const { return read_prefix(count_, calibration); }
GpuTimestampResult GpuTimestamps::read_prefix(unsigned count, GpuClockCalibration calibration) const {
    if (!count || count > count_)
        throw std::out_of_range("Invalid GPU timestamp read count.");
    TAJS_PROFILE_SCOPE_CATEGORY("GPU.Diagnostics.ReadTimestamps", diagnostics::Category::Capture);
    GpuTimestampResult result;
    result.frequency = frequency_;
    result.calibration = calibration;
    result.milliseconds.resize(count - 1U);
    result.intervals.resize(count - 1U, diagnostics::Status::NotRecorded);
    if (!enabled_)
        return result;
    result.ticks.resize(count);
    D3D12_RANGE const read_range{.Begin = 0U, .End = count * sizeof(std::uint64_t)};
    void*             data = nullptr;
    check(readback_->Map(0U, &read_range, &data), "Map completed GPU timestamps");
    auto const* ticks = static_cast<std::uint64_t const*>(data);
    for (unsigned index = 0; index < count; ++index)
        result.ticks[index] = ticks[index];
    constexpr D3D12_RANGE no_writes{.Begin = 0U, .End = 0U};
    readback_->Unmap(0U, &no_writes);
    return decode_gpu_timestamps(result.ticks, frequency_, calibration);
}
} // namespace tajs::graphics
