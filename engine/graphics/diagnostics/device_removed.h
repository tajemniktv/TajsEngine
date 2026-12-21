#pragma once

#include <d3d12.h>
#include "engine/graphics/diagnostics/options.h"

#include <stdexcept>
#include <string_view>

namespace tajs::graphics {
// Keep GetDeviceRemovedReason separate from any secondary DRED query failures.
class DeviceRemovedError final : public std::runtime_error {
public:
    DeviceRemovedError(HRESULT reason, std::string_view operation, std::string_view details = {});
    [[nodiscard]] HRESULT reason() const noexcept { return reason_; }
    [[nodiscard]] std::string_view summary() const noexcept {
        std::string_view const report(what());
        return report.substr(0, report.find('\n'));
    }

private:
    HRESULT reason_;
};

// Call before device creation. Absence of DRED is supported on older runtimes.
void enable_device_removed_diagnostics();
void enable_device_removed_diagnostics(DeviceDiagnosticsStatus& status);
void check_device_removed(ID3D12Device& device, char const* operation);

#ifdef TAJS_WITH_NATIVE_TESTS
enum class DeviceLossPoint { BeforeExecute, AfterExecute };
// Arm the next direct-queue execution at this boundary on the calling thread.
void inject_device_loss_for_test(ID3D12Device& device, DeviceLossPoint point);
#endif
} // namespace tajs::graphics
