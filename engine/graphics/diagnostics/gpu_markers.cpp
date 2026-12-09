#include "engine/graphics/diagnostics/gpu_markers.h"
#include "engine/graphics/diagnostics/options.h"

#if defined(TAJS_PIX_EVENTS)
// The SDK's block copy may read/log bytes after a string's terminating NUL.
// Its documented scalar path preserves exact string bounds for our markers.
#define PIX_ENABLE_BLOCK_ARGUMENT_COPY 0
#include <pix3.h>
#endif

namespace tajs::graphics {
bool begin_gpu_event(ID3D12GraphicsCommandList& list, char const* name, std::uint64_t correlation) noexcept {
#if defined(TAJS_PIX_EVENTS)
    if (graphics_diagnostics_options().gpu_markers) {
        PIXBeginEvent(&list, 0xff89b4faULL, "%s [id=%llu]", name, static_cast<unsigned long long>(correlation));
        return true;
    }
#else
    static_cast<void>(list);
    static_cast<void>(name);
    static_cast<void>(correlation);
#endif
    return false;
}
void end_gpu_event(ID3D12GraphicsCommandList& list) noexcept {
#if defined(TAJS_PIX_EVENTS)
    PIXEndEvent(&list);
#else
    static_cast<void>(list);
#endif
}
} // namespace tajs::graphics
