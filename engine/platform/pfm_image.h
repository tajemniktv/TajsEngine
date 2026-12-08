#pragma once

#include "engine/core/image_pixels.h"

#include <span>
#include <vector>

namespace tajs::platform {
// Portable Float Map: RGB (PF) or grayscale (Pf), either byte order, bottom-up
// storage. Returned RGBA values are linear and include the file's scale factor.
core::LinearImage decode_pfm(std::span<std::uint8_t const> bytes, bool require_nonnegative = true);

// Encodes top-down RGBA as bottom-up, little-endian RGB floats. Signed finite
// data are preserved for numeric textures; PFM does not store alpha.
std::vector<std::uint8_t> encode_pfm(core::LinearImage const& image);
} // namespace tajs::platform
