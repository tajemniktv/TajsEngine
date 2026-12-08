#pragma once

#include "engine/platform/image.h"

namespace tajs::platform {
struct DdsImageInfo {
    ImageExtent extent;
    unsigned    channels = 4; // BC4 is R; BC5 is RG. Missing color channels decode to zero.
    bool        block_compressed = false;
};

bool is_dds_image(std::span<std::uint8_t const> encoded);
DdsImageInfo dds_image_info(std::span<std::uint8_t const> encoded);
// Reads one 2D surface's top mip. Supports BC1–BC5 UNORM and common uncompressed
// RGB(A)/R/RG layouts. Existing source mips are validated; native products rebuild them.
RgbaImage decode_dds_image(std::span<std::uint8_t const> encoded);
} // namespace tajs::platform
