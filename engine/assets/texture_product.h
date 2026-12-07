#pragma once

#include "engine/assets/derived_data.h"
#include "engine/assets/surface_material.h"

#include "engine/core/image_pixels.h"

namespace tajs::assets {
struct TextureProductSettings {
    TextureColorSpace  color_space = TextureColorSpace::Linear;
    TextureCompression compression = TextureCompression::None;
    bool               generate_mips = true;
};

struct TextureProduct {
    TextureProductSettings settings;
    // Rows are tightly packed, including block rows for compressed formats.
    std::vector<core::TextureMip> mips;
    std::vector<std::uint8_t>     bytes;
};

void validate_texture_product_input(platform::RgbaImage const& image, TextureProductSettings settings);
TextureProduct build_texture_product(platform::RgbaImage const& image, TextureProductSettings settings,
                                     DerivedDataOptions const& cache = derived_data_options());
} // namespace tajs::assets
