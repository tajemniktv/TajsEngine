#pragma once

#include <cstdint>

namespace tajs::graphics {
struct GraphicsDiagnosticsOptions {
    bool gpu_timestamps = true;
    bool gpu_markers = true;
    bool resource_events = true;
    bool ray_counters = false;
    bool submission_counters = false;
    bool detailed_gpu = false;
    bool api_validation = false;
    bool gpu_validation = false;
    bool dred_breadcrumbs = false;
    bool dred_page_faults = false;
    bool dred_contexts = false;
};

// Collection switches apply to newly recorded work. Device diagnostics are
// sampled before device creation; changing them later requires a new device.
void configure_graphics_diagnostics(GraphicsDiagnosticsOptions options) noexcept;
GraphicsDiagnosticsOptions graphics_diagnostics_options() noexcept;
bool pix_markers_compiled() noexcept;
std::uint64_t diagnostics_nanoseconds() noexcept;

struct DeviceDiagnosticsStatus {
    GraphicsDiagnosticsOptions requested;
    bool                       api_validation = false;
    bool                       gpu_validation = false;
    bool                       dred_breadcrumbs = false;
    bool                       dred_page_faults = false;
    bool                       dred_contexts = false;
};
} // namespace tajs::graphics
