#pragma once

#include "engine/platform/image.h"

namespace tajs::platform {
ImageExtent tga_image_dimensions(std::span<std::uint8_t const> encoded);
RgbaImage decode_tga_image(std::span<std::uint8_t const> encoded);
std::vector<std::uint8_t> encode_rgba_tga(ImageExtent extent, std::span<std::uint8_t const> values);
std::vector<std::uint8_t> encode_grayscale_tga(ImageExtent extent, std::span<std::uint8_t const> values);
} // namespace tajs::platform
