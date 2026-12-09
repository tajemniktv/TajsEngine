#pragma once

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <optional>
#include <thread>

namespace tajs::platform {
struct SystemLoad {
    int           cpu = -1;
    int           gpu = -1;
    std::uint64_t interval_begin_qpc = 0;
    std::uint64_t sampled_qpc = 0;
    std::uint64_t qpc_frequency = 0;
    bool operator==(SystemLoad const&) const = default;
};

class SystemUtilization {
public:
    explicit SystemUtilization(std::optional<LUID> adapter);
    // CPU is whole-system; GPU is the busiest engine on the selected adapter,
    // summed across processes. Negative values are unavailable, never zero load.
    SystemLoad latest() const;

private:
    std::atomic<int>           cpu_{-1}, gpu_{-1};
    std::atomic<std::uint64_t> sequence_{0}, interval_begin_{0}, sampled_{0}, frequency_{0};
    std::jthread               worker_;
};
} // namespace tajs::platform
