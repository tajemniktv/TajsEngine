#pragma once

#include "engine/platform/image.h"

#include <filesystem>

namespace tajs::assets {

std::filesystem::path default_derived_data_directory();

// The source bytes and decode extent identify a versioned, regenerable RGBA8 product.
platform::RgbaImage decoded_texture(std::span<const std::uint8_t> encoded, unsigned maximum_extent = 0,
                                    const std::filesystem::path &cache = default_derived_data_directory());

} // namespace tajs::assets
