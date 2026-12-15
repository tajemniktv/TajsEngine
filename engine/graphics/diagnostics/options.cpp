#include "engine/graphics/diagnostics/options.h"
#include "engine/core/diagnostics/diagnostics.h"

#include <atomic>
#include <limits>

namespace tajs::graphics {
namespace {
std::atomic<std::uint32_t> flags{1U | 2U | 4U};
}
void configure_graphics_diagnostics(GraphicsDiagnosticsOptions const options) noexcept {
    flags.store((options.gpu_timestamps ? 1U : 0U) | (options.gpu_markers ? 2U : 0U) | (options.resource_events ? 4U : 0U) |
                    (options.detailed_gpu ? 1024U : 0U) | (options.submission_counters ? 512U : 0U) | (options.ray_counters ? 8U : 0U) |
                    (options.api_validation ? 16U : 0U) | (options.gpu_validation ? 32U : 0U) | (options.dred_breadcrumbs ? 64U : 0U) |
                    (options.dred_page_faults ? 128U : 0U) | (options.dred_contexts ? 256U : 0U),
                std::memory_order_relaxed);
}
GraphicsDiagnosticsOptions graphics_diagnostics_options() noexcept {
    auto const value = flags.load(std::memory_order_relaxed);
    return {.gpu_timestamps = (value & 1U) != 0,
            .gpu_markers = (value & 2U) != 0,
            .resource_events = (value & 4U) != 0,
            .ray_counters = (value & 8U) != 0,
            .submission_counters = (value & 512U) != 0,
            .detailed_gpu = (value & 1024U) != 0,
            .api_validation = (value & 16U) != 0,
            .gpu_validation = (value & 32U) != 0,
            .dred_breadcrumbs = (value & 64U) != 0,
            .dred_page_faults = (value & 128U) != 0,
            .dred_contexts = (value & 256U) != 0};
}
bool pix_markers_compiled() noexcept {
#if defined(TAJS_PIX_EVENTS)
    return true;
#else
    return false;
#endif
}
std::uint64_t diagnostics_nanoseconds() noexcept {
    auto const clock = diagnostics::clock_provider();
    auto const ticks = diagnostics::now();
    if (clock.frequency == 0)
        return 0;
    auto const     seconds = ticks / clock.frequency;
    constexpr auto maximum = std::numeric_limits<std::uint64_t>::max();
    if (seconds > maximum / 1'000'000'000ULL)
        return maximum;
    auto const whole = seconds * 1'000'000'000ULL;
    auto const fraction = static_cast<std::uint64_t>(static_cast<long double>(ticks % clock.frequency) * 1'000'000'000.0L /
                                                     static_cast<long double>(clock.frequency));
    return fraction > maximum - whole ? maximum : whole + fraction;
}
} // namespace tajs::graphics
