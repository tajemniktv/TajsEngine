#pragma once

#include <cstdint>
#include <optional>

namespace tajs::platform {
struct ProcessMetrics {
    std::uint64_t begin_qpc = 0;
    std::uint64_t end_qpc = 0;
    std::uint64_t qpc_frequency = 0;
    bool          memory_valid = false;
    std::uint64_t private_commit_bytes = 0;
    std::uint64_t working_set_bytes = 0;
    std::uint64_t peak_working_set_bytes = 0;
    std::uint64_t page_faults = 0;
    // Delta of kernel+user CPU time / wall interval. 100% is one logical core;
    // may exceed 100%. The first sample or a discontinuity has no CPU value.
    std::optional<double>        cpu_core_percent;
    std::optional<std::uint64_t> read_bytes;
    std::optional<std::uint64_t> write_bytes;
};

class ProcessMetricsSampler {
public:
    ProcessMetrics sample() noexcept;

private:
    std::uint64_t previous_qpc_ = 0;
    std::uint64_t previous_cpu_100ns_ = 0;
};
} // namespace tajs::platform
