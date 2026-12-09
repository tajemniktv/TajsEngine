#pragma once

#include "engine/core/diagnostics/diagnostics.h"
#include <cstdint>

namespace tajs::graphics {
// CPU duration of this exact API call. It does not imply GPU completion, a
// display interval, scanout, or generated/source classification on the display.
struct PresentCall {
    std::uint64_t     id = 0;
    std::uint64_t     swapchain_id = 0;
    std::uint64_t     swapchain_generation = 0;
    std::uint64_t     recording_id = 0;
    std::uint64_t     submission_id = 0;
    diagnostics::Tick begin = 0;
    diagnostics::Tick end = 0;
    std::int64_t      result = 0;
    bool              proxy = false;
    bool              vsync = false;
};
} // namespace tajs::graphics
