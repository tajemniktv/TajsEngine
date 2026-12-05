#pragma once

#include <d3d12.h>

namespace tajs::graphics
    {
    // Call before device creation. Absence of DRED is supported on older runtimes.
    void enable_device_removed_diagnostics();
    void check_device_removed(ID3D12Device & device, const char * operation);
    } // namespace tajs::graphics
