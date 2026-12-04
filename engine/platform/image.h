#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace tajs::platform {

struct RgbaImage {
    unsigned width = 0;
    unsigned height = 0;
    std::vector<std::uint8_t> pixels;
};

// Reads PNG and JPEG into top-to-bottom, straight-alpha RGBA8 without color conversion.
RgbaImage decode_texture_image(std::span<const std::uint8_t> encoded);

} // namespace tajs::platform
