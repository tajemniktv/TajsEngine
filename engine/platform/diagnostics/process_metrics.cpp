#include "engine/platform/diagnostics/process_metrics.h"

#include <windows.h>
#include <psapi.h>

namespace tajs::platform {
ProcessMetrics ProcessMetricsSampler::sample() noexcept {
    ProcessMetrics result;
    LARGE_INTEGER  tick{}, frequency{};
    QueryPerformanceCounter(&tick);
    QueryPerformanceFrequency(&frequency);
    result.begin_qpc = static_cast<std::uint64_t>(tick.QuadPart);
    result.qpc_frequency = static_cast<std::uint64_t>(frequency.QuadPart);
    PROCESS_MEMORY_COUNTERS_EX memory{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory))) {
        result.memory_valid = true;
        result.private_commit_bytes = memory.PrivateUsage;
        result.working_set_bytes = memory.WorkingSetSize;
        result.peak_working_set_bytes = memory.PeakWorkingSetSize;
        result.page_faults = memory.PageFaultCount;
    }
    FILETIME creation{}, exit{}, kernel{}, user{};
    if (GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user)) {
        auto as_integer = [](FILETIME value) { return (static_cast<std::uint64_t>(value.dwHighDateTime) << 32U) | value.dwLowDateTime; };
        auto total = as_integer(kernel) + as_integer(user);
        if (previous_qpc_ != 0 && result.begin_qpc > previous_qpc_ && total >= previous_cpu_100ns_ && result.qpc_frequency != 0) {
            double elapsed = static_cast<double>(result.begin_qpc - previous_qpc_) / result.qpc_frequency;
            result.cpu_core_percent = 100.0 * static_cast<double>(total - previous_cpu_100ns_) / (10'000'000.0 * elapsed);
        }
        previous_cpu_100ns_ = total;
        previous_qpc_ = result.begin_qpc;
    } else {
        previous_qpc_ = 0;
    }
    IO_COUNTERS io{};
    if (GetProcessIoCounters(GetCurrentProcess(), &io)) {
        result.read_bytes = io.ReadTransferCount;
        result.write_bytes = io.WriteTransferCount;
    }
    QueryPerformanceCounter(&tick);
    result.end_qpc = static_cast<std::uint64_t>(tick.QuadPart);
    return result;
}
} // namespace tajs::platform
