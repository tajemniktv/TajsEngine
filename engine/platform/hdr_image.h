#pragma once

#include "engine/core/image_pixels.h"

#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>

namespace tajs::platform {
using core::LinearImage;

// Decode stored linear RGBE values to top-down RGBA, with alpha one. Color and exposure metadata are ignored.
LinearImage decode_radiance_hdr(std::span<std::uint8_t const> encoded);
LinearImage read_radiance_hdr(std::filesystem::path const& path);

// PFM stores bottom-up, little-endian RGB float samples with unit scale. Alpha is omitted.
void write_pfm(std::filesystem::path const& path, LinearImage const& image);
} // namespace tajs::platform
