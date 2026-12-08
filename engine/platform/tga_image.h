#pragma once

#include "engine/platform/image.h"

namespace tajs::platform {
ImageExtent tga_image_dimensions(std::span<std::uint8_t const> encoded);
RgbaImage decode_tga_image(std::span<std::uint8_t const> encoded);
} // namespace tajs::platform
