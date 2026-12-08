#pragma once

#include "engine/core/image_pixels.h"

#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>

namespace tajs::platform {
// RGBE conversion uses one shared exponent per pixel and preserves HDR range.
std::vector<std::uint8_t> encode_radiance_hdr(core::LinearImage const& image);
using core::LinearImage;

// Decode stored linear RGBE values to top-down RGBA, with alpha one. Color and exposure metadata are ignored.
LinearImage decode_radiance_hdr(std::span<std::uint8_t const> encoded);
LinearImage read_radiance_hdr(std::filesystem::path const& path);

// Signature-based HDR dispatch. EXR and PFM retain signed float samples;
// numeric maps may opt out of EXR color-primary conversion.
bool is_hdr_image(std::span<std::uint8_t const> encoded) noexcept;
LinearImage decode_hdr_image(std::span<std::uint8_t const> encoded, bool convert_chromaticities = true);

// PFM stores bottom-up, little-endian RGB float samples with unit scale. Alpha is omitted.
void write_pfm(std::filesystem::path const& path, LinearImage const& image);
} // namespace tajs::platform
