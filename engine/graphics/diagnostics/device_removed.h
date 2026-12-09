#pragma once

#include <d3d12.h>
#include "engine/graphics/diagnostics/options.h"

namespace tajs::graphics {
// Call before device creation. Absence of DRED is supported on older runtimes.
void enable_device_removed_diagnostics();
void enable_device_removed_diagnostics(DeviceDiagnosticsStatus& status);
void check_device_removed(ID3D12Device& device, char const* operation);
} // namespace tajs::graphics
