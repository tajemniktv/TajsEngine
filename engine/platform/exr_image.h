#pragma once

#include "engine/core/image_pixels.h"
#include "engine/platform/image.h"

#include <cstdint>
#include <filesystem>
#include <span>

namespace tajs::platform {
bool is_exr_image(std::span<std::uint8_t const> encoded) noexcept;
ImageExtent exr_image_dimensions(std::span<std::uint8_t const> encoded);
// Flat scanline/tiled RGB(A), Y(A), or luminance/chroma. The display window is
// preserved, including its empty border. Signed and HDR samples remain floats.
// Convert color primaries/whitepoint to linear Rec.709; disable for numeric maps.
core::LinearImage decode_exr_image(std::span<std::uint8_t const> encoded, bool convert_chromaticities = true);
void write_scalar_exr(std::filesystem::path const& path, ImageExtent extent, std::span<float const> samples);
} // namespace tajs::platform
