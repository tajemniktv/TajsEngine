#pragma once

#include "engine/platform/image.h"

namespace tajs::platform {
bool is_ktx2_image(std::span<std::uint8_t const> encoded) noexcept;
bool is_webp_image(std::span<std::uint8_t const> encoded) noexcept;

// Static 2D Basis ETC1S/UASTC KTX2 and WebP textures. The decoder preserves
// encoded channel values; the material binding selects linear or sRGB sampling.
ImageExtent compressed_texture_dimensions(std::span<std::uint8_t const> encoded);
RgbaImage decode_compressed_texture(std::span<std::uint8_t const> encoded);
} // namespace tajs::platform
