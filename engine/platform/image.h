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

// Reads PNG, JPEG, TIFF, BMP, TGA, WebP, Basis KTX2, and supported 2D DDS into top-to-bottom,
// straight-alpha RGBA8 without color conversion.
// HDR input is clamped to this RGBA8 contract; rendering uses decode_hdr_image
// and float texture products to preserve its range and precision.
// An output extent limits the longest edge while preserving aspect ratio.
RgbaImage decode_texture_image(std::span<std::uint8_t const> encoded, unsigned maximum_output_extent = 0);
// PNG/JPEG/WIC UNORM channels expanded to float without color conversion or
// alpha premultiplication. Preserves 16-bit PNG data used by RGBD lighting.
core::LinearImage decode_texture_unorm(std::span<std::uint8_t const> encoded);
// Encodes derived importer images without writing a temporary source file.
std::vector<std::uint8_t> encode_texture_png(RgbaImage const& image);
} // namespace tajs::platform
