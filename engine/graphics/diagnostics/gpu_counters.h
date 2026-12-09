#pragma once

#include <d3d12.h>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace tajs::graphics {
struct GpuCounterDescription {
    std::uint32_t index = 0;
    std::string   name, description, group, unit, uuid, data_type;
    unsigned      sample_type = 0;
};
struct GpuCounterValue {
    GpuCounterDescription counter;
    double                value = 0;
    std::uint64_t         integer = 0;
    bool                  is_integer = false;
};

// Dedicated-worker lifetime: construct before Device (before any D3D12 queues).
// Explicitly close sessions/context before Device destruction, including
// exceptional paths. Destroy this owner AFTER Device: GPA's global GpaDestroy
// must run after the native device is released.
// Uses only discrete counters, explicit ClockModeNone, and serializes our workers.
class GpuCounters {
public:
    explicit GpuCounters(std::filesystem::path const& absolute_library);
    ~GpuCounters();
    GpuCounters(GpuCounters const&) = delete;
    GpuCounters& operator=(GpuCounters const&) = delete;
    void open(ID3D12Device& device);
    std::vector<GpuCounterDescription> enumerate() const;
    unsigned select(std::span<std::string const> names);
    void begin();
    void begin_sample(ID3D12GraphicsCommandList& list, unsigned pass, unsigned sample = 0);
    void end_sample();
    void end();
    bool ready() const;
    std::vector<GpuCounterValue> values(unsigned sample = 0) const;
    void close() noexcept;
    std::string version() const;
    static bool compiled();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace tajs::graphics
