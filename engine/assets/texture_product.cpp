#include "engine/assets/texture_product.h"

#include "engine/assets/block_compression.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <stdexcept>

namespace tajs::assets
    {
    namespace
        {
        using platform::RgbaImage;

        constexpr unsigned      rgba_components        = 4U;
        constexpr unsigned      maximum_texture_extent = 16'384U;
        constexpr std::uint32_t product_version        = 1U;
        constexpr std::uint32_t builder_version        = 1U;

        const auto srgb_to_linear = []
            {
            std::array < double, 256U > table{};
            for (std::size_t i = 0U; i < table . size(); ++i)
                {
                const double value = static_cast <double>(i) / 255.0;
                table[i]           = value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
                }
            return table;
            }();

        double encode_srgb(double linear)
            {
            return 255.0 * (linear <= 0.0031308 ? linear * 12.92 : 1.055 * std::pow(linear, 1.0 / 2.4) - 0.055);
            }

        RgbaImage downsample(const RgbaImage & source, TextureColorSpace color_space)
            {
            const unsigned width = std::max(1u, source . width / 2U);
            const unsigned height = std::max(1u, source . height / 2U);
            RgbaImage destination{width, height, std::vector <std::uint8_t>(static_cast <std::size_t>(width) * height * rgba_components)};
            const bool srgb = color_space == TextureColorSpace::SRgb;
            const double area = static_cast <double>(source . width) * static_cast <double>(source . height);
            for (unsigned y = 0U; y < height; ++y)
                {
                const unsigned top    = y * source . height;
                const unsigned bottom = top + source . height;
                for (unsigned x = 0U; x < width; ++x)
                    {
                    const unsigned left  = x * source . width;
                    const unsigned right = left + source . width;
                    std::array < double, rgba_components > sum{};
                    // Measure source coverage in scaled integer coordinates, including odd-size edge texels.
                    for (unsigned sy = top / height; sy * height < bottom; ++sy)
                        {
                        const unsigned covered_y = std::min(bottom, (sy + 1U) * height) - std::max(top, sy * height);
                        for (unsigned sx = left / width; sx * width < right; ++sx)
                            {
                            const unsigned covered_x = std::min(right, (sx + 1U) * width) - std::max(left, sx * width);
                            const unsigned weight    = covered_x * covered_y;
                            const auto     offset    = (static_cast <std::size_t>(sy) * source . width + sx) * rgba_components;
                            for (unsigned component = 0U; component < rgba_components; ++component)
                                {
                                const unsigned value  = source . pixels[offset + component];
                                const double   linear = srgb && component < 3U ? srgb_to_linear[value] : static_cast <double>(value);
                                sum[component]       += static_cast <double>(weight) * linear;
                                }
                            }
                        }
                    const auto offset = (static_cast <std::size_t>(y) * width + x) * rgba_components;
                    for (unsigned component = 0U; component < rgba_components; ++component)
                        {
                        const double average                     = sum[component] / area;
                        const double encoded                     = srgb && component < 3U ? encode_srgb(average) : average;
                        destination . pixels[offset + component] = static_cast <std::uint8_t>(std::clamp(std::lround(encoded), 0L, 255L));
                        }
                    }
                }
            return destination;
            }

        std::array <std::uint8_t, 11U> cache_settings(const RgbaImage & image, TextureProductSettings settings)
            {
            std::array <std::uint8_t, 11U> bytes{};
            for (std::size_t byte = 0U; byte < 4U; ++byte)
                {
                bytes[byte]     = static_cast <std::uint8_t>(image . width >> (byte * 8U));
                bytes[byte + 4U] = static_cast <std::uint8_t>(image . height >> (byte * 8U));
                }
            bytes[8U]  = static_cast <std::uint8_t>(settings . color_space);
            bytes[9U]  = static_cast <std::uint8_t>(settings . compression);
            bytes[10U] = settings . generate_mips ? std::uint8_t{1U} : std::uint8_t{0U};
            return bytes;
            }
        } // namespace

    void validate_texture_product_input(const RgbaImage & image, TextureProductSettings settings)
        {
        if (image . width == 0U || image . height == 0U || image . width > maximum_texture_extent || image . height > maximum_texture_extent)
            {
            throw std::invalid_argument("Invalid dimensions for a sampled texture.");
            }
        if (image . pixels . size() != static_cast <std::size_t>(image . width) * image . height * rgba_components)
            {
            throw std::invalid_argument("Texture dimensions do not match the number of RGBA8 bytes.");
            }
        if (settings . color_space != TextureColorSpace::Linear && settings . color_space != TextureColorSpace::SRgb)
            {
            throw std::invalid_argument("Texture products require an effective linear or sRGB color space.");
            }
        if (settings . compression < TextureCompression::None || settings . compression > TextureCompression::BC7)
            {
            throw std::invalid_argument("Unknown texture compression format.");
            }
        if (settings . compression != TextureCompression::None && (image . width % 4U != 0U || image . height % 4U != 0U))
            {
            throw std::invalid_argument("Block compression requires texture width and height divisible by four.");
            }
        if (settings . compression == TextureCompression::BC5 && settings . color_space == TextureColorSpace::SRgb)
            {
            throw std::invalid_argument("BC5 requires linear two-channel data.");
            }
        }

    TextureProduct build_texture_product(const RgbaImage & image, TextureProductSettings settings, const DerivedDataOptions & cache)
        {
        validate_texture_product_input(image, settings);
        TextureProduct result{settings, {}, {}};
        const auto levels = settings . generate_mips ? static_cast <unsigned>(std::bit_width(std::max(image . width, image . height))) : 1u;
        result . mips . reserve(levels);
        const bool  compressed  = settings . compression != TextureCompression::None;
        const auto  block_bytes = static_cast <unsigned>(block_compression::block_bytes(settings . compression));
        auto        width       = image . width;
        auto        height      = image . height;
        std::size_t end         = 0U;
        for (unsigned level = 0U; level < levels; ++level)
            {
            const auto row_bytes = compressed ? ((width + 3U) / 4U) * block_bytes : width * rgba_components;
            const auto row_count = compressed ? (height + 3U) / 4U : height;
            result . mips . push_back({width, height, row_bytes, row_count, end});
            end    += static_cast <std::size_t>(row_bytes) * row_count;
            width  = std::max(1u, width / 2U);
            height = std::max(1u, height / 2U);
            }

        // Keep uncompressed mip zero in the decoded-image cache only.
        const auto build_offset = compressed ? 0u : image . pixels . size();
        if (build_offset == end)
            {
            result . bytes = image . pixels;
            return result;
            }
        const auto generate = [&]
            {
            std::vector <std::uint8_t> bytes(end - build_offset);
            RgbaImage                  mip;
            for (unsigned level = 0U; level < levels; ++level)
                {
                if (level != 0U)
                    mip = downsample(level == 1U ? image : mip, settings . color_space);
                const auto & layout = result . mips[level];
                if (layout . offset < build_offset)
                    continue;
                auto * target = bytes . data() + (layout . offset - build_offset);
                if (compressed)
                    {
                    block_compression::encode(level != 0U ? mip : image, settings . compression, target, layout . row_bytes);
                    }
                else
                    {
                    std::ranges::copy(mip . pixels, target);
                    }
                }
            return bytes;
            };
        const auto stable_settings = cache_settings(image, settings);
        auto       built           = derived_bytes(
                                   {
                                   .product         = "texture-mip-chain",
                                   .product_version = product_version,
                                   .builder_version = builder_version,
                                   .input           = image . pixels,
                                   .settings        = stable_settings
                                   },
                                   cache,
                                   generate
                                  );
        if (built . size() != end - build_offset)
            built = generate();
        if (compressed)
            {
            result . bytes = std::move(built);
            }
        else
            {
            result . bytes . reserve(end);
            result . bytes . insert(result . bytes . end(), image . pixels . begin(), image . pixels . end());
            result . bytes . insert(result . bytes . end(), built . begin(), built . end());
            }
        return result;
        }
    } // namespace tajs::assets
