#pragma once

#include "engine/core/image_pixels.h"

#include <filesystem>
#include <span>

namespace tajs::platform {
// Height samples are data: retain native 16-bit PNG/TIFF and floating-point
// TIFF/PFM/HDR precision, without applying an RGB transfer function.
core::LinearImage decode_heightmap_image(std::span<std::uint8_t const> encoded);
core::LinearImage read_heightmap_image(std::filesystem::path const& path);
} // namespace tajs::platform
