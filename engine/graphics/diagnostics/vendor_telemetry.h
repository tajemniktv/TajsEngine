#pragma once

#include <windows.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace tajs::graphics {
enum class VendorStatus { Disabled, NotCompiled, Initializing, Available, Unsupported, Error };
char const* vendor_status_name(VendorStatus status);

struct VendorMetric {
    std::string           name;
    std::string           unit;
    VendorStatus          status = VendorStatus::Unsupported;
    std::optional<double> value;
};

struct VendorTelemetrySnapshot {
    VendorStatus                 status = VendorStatus::Disabled;
    std::string                  reason;
    LUID                         adapter{};
    std::string                  driver_version;
    std::string                  software_version;
    std::uint64_t                begin_qpc = 0;
    std::uint64_t                end_qpc = 0;
    std::uint64_t                qpc_frequency = 0;
    std::int64_t                 source_epoch_ms = 0;
    unsigned                     requested_interval_ms = 1000;
    unsigned                     effective_interval_ms = 1000;
    bool                         source_clock_discontinuity = false;
    std::array<VendorMetric, 10> metrics;
};

// One monitoring worker per editor device. Own history lives in the engine; current
// ADLX metrics do not start or disturb the driver's shared tracking buffer.
// No tuning APIs are used. The optional SDK is supplied outside the repository.
class AdlxTelemetry {
public:
    explicit AdlxTelemetry(LUID adapter, unsigned interval_ms = 1000, std::uint32_t metric_mask = 0x3ff);
    ~AdlxTelemetry();
    AdlxTelemetry(AdlxTelemetry const&) = delete;
    AdlxTelemetry& operator=(AdlxTelemetry const&) = delete;
    VendorTelemetrySnapshot latest() const;
    static bool compiled();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

struct AgsDeviceInfo {
    std::string   name;
    unsigned      vendor_id = 0;
    unsigned      device_id = 0;
    unsigned      compute_units = 0;
    unsigned      work_groups = 0;
    std::uint64_t local_bytes = 0;
};

struct AgsInfo {
    VendorStatus status = VendorStatus::NotCompiled;
    std::string  reason;
    std::string  driver_version;
    std::string  software_version;
    // AGS enumeration has no DXGI LUID in this interface. Entries are not silently
    // matched to the rendering device by enumeration order or ambiguous PCI IDs.
    std::vector<AgsDeviceInfo> devices;
};

AgsInfo query_ags_info(std::filesystem::path const& absolute_library);
} // namespace tajs::graphics
