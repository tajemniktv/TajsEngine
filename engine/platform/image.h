#pragma once

#include "engine/core/image_pixels.h"

#include <cstdint>
#include <span>
#include <vector>

namespace tajs::platform {
using core::RgbaImage;

struct ImageExtent {
    unsigned width = 0;
    unsigned height = 0;
};

ImageExtent texture_image_dimensions(std::span<std::uint8_t const> encoded);

// Reads PNG, JPEG, TGA, and supported 2D DDS into top-to-bottom, straight-alpha RGBA8 without color conversion.
// An output extent limits the longest edge while preserving aspect ratio.
RgbaImage decode_texture_image(std::span<std::uint8_t const> encoded, unsigned maximum_output_extent = 0);
// Encodes derived importer images without writing a temporary source file.
std::vector<std::uint8_t> encode_texture_png(RgbaImage const& image);
} // namespace tajs::platform
