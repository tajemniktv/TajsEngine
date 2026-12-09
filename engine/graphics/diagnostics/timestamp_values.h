#pragma once

#include "engine/core/diagnostics/diagnostics.h"
#include "engine/graphics/diagnostics/submission.h"

#include <cstdint>
#include <span>
#include <vector>

namespace tajs::graphics {
struct GpuTimestampResult {
    diagnostics::Status              status = diagnostics::Status::NotRecorded;
    std::uint64_t                    frequency = 0;
    GpuClockCalibration              calibration;
    std::vector<std::uint64_t>       ticks;
    std::vector<double>              milliseconds;
    std::vector<diagnostics::Status> intervals;
};

// Consecutive GPU timestamps share one queue clock. CPU/QPC calibration does
// not change these durations and cannot turn an invalid interval into zero work.
inline GpuTimestampResult decode_gpu_timestamps(std::span<std::uint64_t const> ticks, std::uint64_t frequency,
                                                GpuClockCalibration calibration = {}) {
    GpuTimestampResult result;
    result.frequency = frequency;
    result.calibration = calibration;
    result.ticks.assign(ticks.begin(), ticks.end());
    result.status = frequency ? diagnostics::Status::Valid : diagnostics::Status::Unsupported;
    if (ticks.size() < 2) {
        result.status = diagnostics::Status::Error;
        return result;
    }
    result.intervals.resize(ticks.size() - 1);
    result.milliseconds.resize(ticks.size() - 1);
    for (std::size_t i = 0; i + 1 < ticks.size(); ++i) {
        auto const valid = frequency != 0 && ticks[i + 1] >= ticks[i];
        result.intervals[i] = valid            ? diagnostics::Status::Valid
                              : frequency == 0 ? diagnostics::Status::Unsupported
                                               : diagnostics::Status::Error;
        if (valid)
            result.milliseconds[i] = static_cast<double>(ticks[i + 1] - ticks[i]) * 1000.0 / static_cast<double>(frequency);
        else
            result.status = result.intervals[i];
    }
    return result;
}
} // namespace tajs::graphics
