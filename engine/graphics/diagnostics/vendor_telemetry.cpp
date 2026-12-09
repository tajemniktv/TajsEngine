#include "engine/graphics/diagnostics/vendor_telemetry.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <thread>

#if defined(TAJS_HAS_ADLX)
#include <ADLXHelper/Windows/Cpp/ADLXHelper.h>
#include <Include/IPerformanceMonitoring.h>
#include <Include/ISystem2.h>
#endif
#if defined(TAJS_HAS_AGS)
#include <d3d11.h>
#include <d3d12.h>
// AGS excludes its SDK includes, not the types referenced by its declarations.
#define AGS_EXCLUDE_DIRECTX_TYPES
#include <amd_ags.h>
#endif

namespace tajs::graphics {
namespace {
std::uint64_t qpc() {
    LARGE_INTEGER result{};
    QueryPerformanceCounter(&result);
    return static_cast<std::uint64_t>(result.QuadPart);
}
std::uint64_t frequency() {
    LARGE_INTEGER result{};
    QueryPerformanceFrequency(&result);
    return static_cast<std::uint64_t>(result.QuadPart);
}
std::array<VendorMetric, 10> metrics() {
    auto metric = [](char const* name, char const* unit) {
        VendorMetric value;
        value.name = name;
        value.unit = unit;
        return value;
    };
    return {metric("GPU utilization", "%"),   metric("Core clock", "MHz"), metric("Memory clock", "MHz"), metric("Temperature", "C"),
            metric("Hotspot", "C"),           metric("GPU power", "W"),    metric("Board power", "W"),    metric("Fan speed", "RPM"),
            metric("Dedicated memory", "MB"), metric("Voltage", "mV")};
}
} // namespace

char const* vendor_status_name(VendorStatus status) {
    switch (status) {
        case VendorStatus::Disabled:
            return "Disabled";
        case VendorStatus::NotCompiled:
            return "Not compiled";
        case VendorStatus::Initializing:
            return "Initializing";
        case VendorStatus::Available:
            return "Available";
        case VendorStatus::Unsupported:
            return "Unsupported";
        case VendorStatus::Error:
            return "Error";
    }
    return "Unknown";
}

struct AdlxTelemetry::Impl {
    mutable std::mutex          mutex;
    std::condition_variable_any wake;
    VendorTelemetrySnapshot     snapshot;
    std::jthread                worker;

    void publish(VendorTelemetrySnapshot value) {
        std::lock_guard lock(mutex);
        snapshot = std::move(value);
    }

    void run(std::stop_token stop, LUID adapter, unsigned interval_ms, std::uint32_t mask) {
        VendorTelemetrySnapshot value;
        value.adapter = adapter;
        value.metrics = metrics();
        value.qpc_frequency = frequency();
        value.requested_interval_ms = interval_ms;
        value.effective_interval_ms = std::clamp(interval_ms, 100U, 60000U);
#if defined(TAJS_HAS_ADLX)
        try {
            // Helper outlives every interface, including exception paths.
            ADLXHelper helper;
            auto       result = helper.Initialize();
            if (!ADLX_SUCCEEDED(result)) {
                value.status = VendorStatus::Error;
                value.reason = "ADLX initialization failed: " + std::to_string(result);
                publish(std::move(value));
                return;
            }
            adlx::IADLXPerformanceMonitoringServicesPtr service;
            adlx::IADLXGPUListPtr                       devices;
            if (!ADLX_SUCCEEDED(helper.GetSystemServices()->GetPerformanceMonitoringServices(&service)) ||
                !ADLX_SUCCEEDED(helper.GetSystemServices()->GetGPUs(&devices))) {
                value.status = VendorStatus::Unsupported;
                value.reason = "ADLX monitoring or GPU enumeration is unavailable";
                publish(std::move(value));
                return;
            }
            adlx::IADLXGPUPtr selected;
            for (auto index = devices->Begin(); index != devices->End(); ++index) {
                adlx::IADLXGPUPtr candidate;
                if (!ADLX_SUCCEEDED(devices->At(index, &candidate))) {
                    continue;
                }
                adlx::IADLXGPU2Ptr extended(candidate);
                ADLX_LUID          luid{};
                if (extended && ADLX_SUCCEEDED(extended->LUID(&luid)) && luid.lowPart == adapter.LowPart &&
                    luid.highPart == adapter.HighPart) {
                    selected = candidate;
                    char const* version = nullptr;
                    if (ADLX_SUCCEEDED(extended->AMDWindowsDriverVersion(&version)) && version) {
                        value.driver_version = version;
                    }
                    if (ADLX_SUCCEEDED(extended->AMDSoftwareVersion(&version)) && version) {
                        value.software_version = version;
                    }
                    break;
                }
            }
            if (!selected) {
                value.status = VendorStatus::Unsupported;
                value.reason = "Rendering adapter could not be matched by ADLX GPU LUID";
                publish(std::move(value));
                return;
            }
            adlx::IADLXGPUMetricsSupportPtr support;
            if (!ADLX_SUCCEEDED(service->GetSupportedGPUMetrics(selected, &support))) {
                value.status = VendorStatus::Unsupported;
                value.reason = "ADLX metric support query failed";
                publish(std::move(value));
                return;
            }
            using Support = adlx::IADLXGPUMetricsSupport;
            auto const support_methods = std::array{
                &Support::IsSupportedGPUUsage,           &Support::IsSupportedGPUClockSpeed,         &Support::IsSupportedGPUVRAMClockSpeed,
                &Support::IsSupportedGPUTemperature,     &Support::IsSupportedGPUHotspotTemperature, &Support::IsSupportedGPUPower,
                &Support::IsSupportedGPUTotalBoardPower, &Support::IsSupportedGPUFanSpeed,           &Support::IsSupportedGPUVRAM,
                &Support::IsSupportedGPUVoltage};
            std::array<bool, 10> available{};
            for (std::size_t i = 0; i < available.size(); ++i) {
                adlx_bool yes = false;
                bool      enabled = (mask & (1U << i)) != 0;
                available[i] = enabled && ADLX_SUCCEEDED((static_cast<Support*>(support)->*support_methods[i])(&yes)) && yes;
                value.metrics[i].status = !enabled       ? VendorStatus::Disabled
                                          : available[i] ? VendorStatus::Initializing
                                                         : VendorStatus::Unsupported;
            }
            std::uint64_t previous_qpc = 0;
            std::int64_t  previous_epoch = 0;
            while (!stop.stop_requested()) {
                value.begin_qpc = qpc();
                value.source_epoch_ms = 0;
                adlx::IADLXGPUMetricsPtr current;
                auto                     sampled = service->GetCurrentGPUMetrics(selected, &current);
                value.status = ADLX_SUCCEEDED(sampled) ? VendorStatus::Available : VendorStatus::Error;
                value.reason = ADLX_SUCCEEDED(sampled) ? "Device-wide current metrics; engine polling cadence"
                                                       : "ADLX sample failed: " + std::to_string(sampled);
                for (std::size_t i = 0; i < available.size(); ++i) {
                    auto& metric = value.metrics[i];
                    metric.value.reset();
                    if (!available[i]) {
                        continue;
                    }
                    metric.status = VendorStatus::Error;
                    if (!current) {
                        continue;
                    }
                    adlx_double floating = 0;
                    adlx_int    integer = 0;
                    ADLX_RESULT status = ADLX_FAIL;
                    switch (i) {
                        case 0:
                            status = current->GPUUsage(&floating);
                            break;
                        case 1:
                            status = current->GPUClockSpeed(&integer);
                            floating = integer;
                            break;
                        case 2:
                            status = current->GPUVRAMClockSpeed(&integer);
                            floating = integer;
                            break;
                        case 3:
                            status = current->GPUTemperature(&floating);
                            break;
                        case 4:
                            status = current->GPUHotspotTemperature(&floating);
                            break;
                        case 5:
                            status = current->GPUPower(&floating);
                            break;
                        case 6:
                            status = current->GPUTotalBoardPower(&floating);
                            break;
                        case 7:
                            status = current->GPUFanSpeed(&integer);
                            floating = integer;
                            break;
                        case 8:
                            status = current->GPUVRAM(&integer);
                            floating = integer;
                            break;
                        case 9:
                            status = current->GPUVoltage(&integer);
                            floating = integer;
                            break;
                    }
                    if (ADLX_SUCCEEDED(status) && std::isfinite(floating)) {
                        metric.status = VendorStatus::Available;
                        metric.value = floating;
                    }
                }
                if (current && !ADLX_SUCCEEDED(current->TimeStamp(&value.source_epoch_ms))) {
                    value.source_epoch_ms = 0;
                }
                value.end_qpc = qpc();
                value.source_clock_discontinuity = false;
                if (previous_qpc != 0 && value.source_epoch_ms != 0 && previous_epoch != 0) {
                    double elapsed = 1000.0 * static_cast<double>(value.begin_qpc - previous_qpc) / value.qpc_frequency;
                    value.source_clock_discontinuity = std::abs(static_cast<double>(value.source_epoch_ms - previous_epoch) - elapsed) >
                                                       std::max(2000.0, 2.0 * value.effective_interval_ms);
                }
                previous_qpc = value.begin_qpc;
                previous_epoch = value.source_epoch_ms;
                publish(value);
                std::unique_lock lock(mutex);
                wake.wait_for(lock, stop, std::chrono::milliseconds(value.effective_interval_ms), [] { return false; });
            }
        } catch (std::exception const& error) {
            value.status = VendorStatus::Error;
            value.reason = error.what();
            publish(std::move(value));
        }
#else
        (void)stop;
        (void)mask;
        value.status = VendorStatus::NotCompiled;
        value.reason = "Build with a local ADLX SDK to enable this optional monitoring adapter";
        publish(std::move(value));
#endif
    }
};

AdlxTelemetry::AdlxTelemetry(LUID adapter, unsigned interval_ms, std::uint32_t mask) : impl_(std::make_unique<Impl>()) {
    impl_->snapshot.status = VendorStatus::Initializing;
    impl_->snapshot.metrics = metrics();
    impl_->worker = std::jthread([implementation = impl_.get(), adapter, interval_ms, mask](std::stop_token stop) {
        implementation->run(stop, adapter, interval_ms, mask);
    });
}
AdlxTelemetry::~AdlxTelemetry() = default;
VendorTelemetrySnapshot AdlxTelemetry::latest() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->snapshot;
}
bool AdlxTelemetry::compiled() {
#if defined(TAJS_HAS_ADLX)
    return true;
#else
    return false;
#endif
}

AgsInfo query_ags_info(std::filesystem::path const& absolute_library) {
    AgsInfo result;
#if defined(TAJS_HAS_AGS)
    if (!absolute_library.is_absolute()) {
        result.status = VendorStatus::Error;
        result.reason = "AGS requires an explicit absolute library path";
        return result;
    }
    HMODULE library = LoadLibraryExW(absolute_library.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!library) {
        result.status = VendorStatus::Error;
        result.reason = "AGS library could not be loaded: " + std::to_string(GetLastError());
        return result;
    }
    struct ModuleGuard {
        explicit ModuleGuard(HMODULE module) : value(module) {}
        ModuleGuard(ModuleGuard const&) = delete;
        ModuleGuard& operator=(ModuleGuard const&) = delete;
        HMODULE value;
        ~ModuleGuard() { FreeLibrary(value); }
    } module_guard{library};
    auto        initialize = reinterpret_cast<AGS_INITIALIZE>(GetProcAddress(library, "agsInitialize"));
    auto        terminate = reinterpret_cast<AGS_DEINITIALIZE>(GetProcAddress(library, "agsDeInitialize"));
    AGSContext* context = nullptr;
    AGSGPUInfo  information{};
    if (!initialize || !terminate || initialize(AGS_CURRENT_VERSION, nullptr, &context, &information) != AGS_SUCCESS) {
        result.status = VendorStatus::Error;
        result.reason = "AGS initialization or API version negotiation failed";
        return result;
    }
    struct ContextGuard {
        ContextGuard(AGSContext* context, AGS_DEINITIALIZE deinitialize) : value(context), terminate(deinitialize) {}
        ContextGuard(ContextGuard const&) = delete;
        ContextGuard& operator=(ContextGuard const&) = delete;
        AGSContext*      value;
        AGS_DEINITIALIZE terminate;
        ~ContextGuard() { terminate(value); }
    } context_guard{context, terminate};
    result.status = VendorStatus::Available;
    result.reason = "Optional AGS enumeration; native DXGI/D3D12 caps remain authoritative";
    if (information.driverVersion) {
        result.driver_version = information.driverVersion;
    }
    if (information.radeonSoftwareVersion) {
        result.software_version = information.radeonSoftwareVersion;
    }
    for (int i = 0; i < information.numDevices; ++i) {
        auto const& device = information.devices[i];
        result.devices.push_back({device.adapterString ? device.adapterString : "", static_cast<unsigned>(device.vendorId),
                                  static_cast<unsigned>(device.deviceId), static_cast<unsigned>(std::max(device.numCUs, 0)),
                                  static_cast<unsigned>(std::max(device.numWGPs, 0)), device.localMemoryInBytes});
    }
#else
    (void)absolute_library;
    result.reason = "Build with a local AGS SDK to enable optional device information";
#endif
    return result;
}
} // namespace tajs::graphics
