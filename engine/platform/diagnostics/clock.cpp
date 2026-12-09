#include "engine/platform/diagnostics/clock.h"
#include "engine/core/diagnostics/diagnostics.h"

#if defined(_WIN32)
#include <Windows.h>
#endif

namespace tajs::platform::diagnostics {
#if defined(_WIN32)
namespace {
tajs::diagnostics::Tick qpc_ticks() noexcept {
    LARGE_INTEGER value{};
    QueryPerformanceCounter(&value);
    return static_cast<tajs::diagnostics::Tick>(value.QuadPart);
}
}
#endif
bool install_native_clock() noexcept {
#if defined(_WIN32)
    LARGE_INTEGER frequency{};
    if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0) {
        return false;
    }
    return tajs::diagnostics::install_clock({qpc_ticks, static_cast<std::uint64_t>(frequency.QuadPart), 2, "QPC"});
#else
    return true; // Core already supplies the monotonic steady clock.
#endif
}
}
