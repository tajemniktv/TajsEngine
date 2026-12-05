#pragma once

#include "engine/assets/derived_data.h"
#include "engine/assets/surface_material.h"

#include <cstddef>

namespace tajs::assets
    {
    struct TextureProductSettings
        {
        TextureColorSpace  color_space   = TextureColorSpace::Linear;
        TextureCompression compression   = TextureCompression::None;
        bool               generate_mips = true;
        };

    struct TextureMip
        {
        unsigned    width;
        unsigned    height;
        unsigned    row_bytes;
        unsigned    row_count;
        std::size_t offset;
        };

    struct TextureProduct
        {
        TextureProductSettings     settings;
        // Rows are tightly packed, including block rows for compressed formats.
        std::vector <TextureMip>   mips;
        std::vector <std::uint8_t> bytes;
        };

    void           validate_texture_product_input(const platform::RgbaImage & image, TextureProductSettings settings);
    TextureProduct build_texture_product(
            const platform::RgbaImage & image,
            TextureProductSettings      settings,
            const DerivedDataOptions &  cache = derived_data_options()
            );
    } // namespace tajs::assets
