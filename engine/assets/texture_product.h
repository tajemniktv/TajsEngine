#pragma once

#include "engine/assets/derived_data.h"
#include "engine/assets/surface_material.h"

#include "engine/core/image_pixels.h"

namespace tajs::assets {
struct NormalSelection;
struct Texture2DAsset;
bool has_negative_normal_z(platform::RgbaImage const& image);
NormalSelection measure_normal_products(Texture2DAsset const& texture, double limit_degrees);

struct TextureProductSettings {
    TextureColorSpace  color_space = TextureColorSpace::Linear;
    TextureCompression compression = TextureCompression::None;
    bool               generate_mips = true;
    unsigned           max_dimension = 0;
};

struct TextureProduct {
    TextureProductSettings settings;
    bool                   float_pixels = false;
    // Rows are tightly packed, including block rows for compressed formats.
    std::vector<core::TextureMip> mips;
    std::vector<std::uint8_t>     bytes;
};

// Convert a tangent normal when the importer reverses the chart's V axis.
// Reconstruct positive Z only for sources that encode XY alone.
void reflect_normal_map_v(core::RgbaImage& image, bool reconstruct_positive_z);

// Linear inputs with a common extent. The derived GB view uses the existing
// UNORM8 decoder, so higher-precision source bytes remain available separately.
std::shared_ptr<ImageAsset const> metallic_roughness_image(std::shared_ptr<ImageAsset const> const& primary,
                                                           std::shared_ptr<ImageAsset const> const& metallic,
                                                           MetallicRoughnessChannels                channels);

TextureProduct cached_texture_product(std::span<std::uint8_t const> encoded, TextureProductSettings settings,
                                      DerivedDataOptions const& cache = derived_data_options());
void validate_texture_product_input(platform::RgbaImage const& image, TextureProductSettings settings);
TextureProduct build_texture_product(platform::RgbaImage const& image, TextureProductSettings settings,
                                     DerivedDataOptions const& cache = derived_data_options());
// Scene-linear float textures keep negative values and HDR range. Mips use area
// averaging in linear space, including odd-sized edges; no byte quantization.
TextureProduct build_hdr_texture_product(core::LinearImage const& image, bool generate_mips, unsigned max_dimension = 0);
} // namespace tajs::assets
