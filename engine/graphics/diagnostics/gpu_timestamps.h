#pragma once

#include "engine/graphics/diagnostics/timestamp_values.h"

#include <d3d12.h>
#include <wrl/client.h>

#include <cstdint>
#include <span>
#include <vector>

namespace tajs::graphics {
class Device;

class GpuTimestamps {
public:
    GpuTimestamps(Device& graphics, unsigned interval_count);
    GpuTimestamps(ID3D12Device& device, std::uint64_t frequency, unsigned interval_count,
                  D3D12_QUERY_HEAP_TYPE type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP);

    void enabled(bool value) noexcept { enabled_ = value; }
    [[nodiscard]] bool enabled() const noexcept { return enabled_; }
    void stamp(ID3D12GraphicsCommandList& list, unsigned slot) const;
    void resolve(ID3D12GraphicsCommandList& list) const;
    // Dynamic scope lists write a contiguous prefix. Unwritten slots must never be resolved.
    void resolve_prefix(ID3D12GraphicsCommandList& list, unsigned count) const;
    [[nodiscard]] GpuTimestampResult read_prefix(unsigned count, GpuClockCalibration calibration = {}) const;
    void read(std::span<double> milliseconds, std::span<bool> available) const;
    [[nodiscard]] GpuTimestampResult read_result(GpuClockCalibration calibration = {}) const;

private:
    Microsoft::WRL::ComPtr<ID3D12QueryHeap> queries_;
    Microsoft::WRL::ComPtr<ID3D12Resource>  readback_;
    std::uint64_t                           frequency_;
    unsigned                                count_;
    bool                                    enabled_ = true;
};
} // namespace tajs::graphics
