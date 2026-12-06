#pragma once

#include "engine/assets/surface_material.h"
#include "engine/platform/image.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>

namespace tajs::assets::block_compression
    {
    using Pixel = std::array <int, 4>;
    using Block = std::array <Pixel, 16>;

    constexpr std::size_t block_bytes(assets::TextureCompression const format)
        {
        return format == assets::TextureCompression::BC1 ? 8 : 16;
        }

    inline void write_little_endian(std::uint8_t * out, std::uint64_t const value, unsigned const size)
        {
        for (unsigned i = 0; i < size; ++i)
            out[i] = static_cast <std::uint8_t>(value >> (8 * i));
        }

    inline int color_error(Pixel const & left, Pixel const & right, unsigned const channels)
        {
        int error = 0;
        for (unsigned i = 0; i < channels; ++i)
            {
            auto const difference = left[i] - right[i];
            error                 += difference * difference;
            }
        return error;
        }

    inline std::array <Pixel, 2> endpoints(Block const & block, unsigned const channels, bool const mask)
        {
        std::size_t first = 0;
        if (mask)
            {
            while (first < block . size() && block[first][3] < 128)
                ++first;
            if (first == block . size())
                return {};
            }
        // Two sweeps provide a color axis without a per-block endpoint search.
        auto const farthest = [&](Pixel const & reference) -> Pixel const &
            {
            auto * endpoint = &block[first];
            int    best     = -1;
            for (auto const & pixel : block)
                {
                if (mask && pixel[3] < 128)
                    continue;
                if (auto const distance = color_error(reference, pixel, channels); distance > best)
                    {
                    best     = distance;
                    endpoint = &pixel;
                    }
                }
            return *endpoint;
            };
        auto const & a = farthest(block[first]);
        return {a, farthest(a)};
        }

    inline unsigned rgb565(Pixel const & pixel)
        {
        auto const scale = [](int const value, int const maximum) { return static_cast <unsigned>((value * maximum + 127) / 255); };
        return (scale(pixel[0], 31) << 11) | (scale(pixel[1], 63) << 5) | scale(pixel[2], 31);
        }

    inline Pixel rgb565(unsigned const color)
        {
        auto const r = static_cast <int>(color >> 11);
        auto const g = static_cast <int>((color >> 5) & 63);
        auto const b = static_cast <int>(color & 31);
        return {(r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2), 255};
        }

    inline void encode_color(Block const & block, std::uint8_t * out, bool const mask)
        {
        auto const ends  = endpoints(block, 3, mask);
        auto       first = rgb565(ends[0]);
        auto       last  = rgb565(ends[1]);
        if (mask ? first > last : first < last)
            std::swap(first, last);
        bool const            three_colors = mask || first == last;
        std::array <Pixel, 4> palette{rgb565(first), rgb565(last), {}, {}};
        for (unsigned i = 0; i < 3; ++i)
            {
            auto const a  = palette[0][i];
            auto const b  = palette[1][i];
            palette[2][i] = three_colors ? (a + b) / 2 : (2 * a + b) / 3;
            palette[3][i] = (a + 2 * b) / 3;
            }
        std::uint32_t indices = 0;
        for (unsigned i = 0; i < block . size(); ++i)
            {
            unsigned selector = 3;
            if (!mask || block[i][3] >= 128)
                {
                int best = std::numeric_limits <int>::max();
                for (unsigned j = 0; j < (three_colors ? 3U : 4U); ++j)
                    {
                    if (auto const error = color_error(block[i], palette[j], 3); error < best)
                        {
                        best     = error;
                        selector = j;
                        }
                    }
                }
            indices |= selector << (2 * i);
            }
        write_little_endian(out, first, 2);
        write_little_endian(out + 2, last, 2);
        write_little_endian(out + 4, indices, 4);
        }

    inline void encode_channel(Block const & block, std::uint8_t * out, unsigned channel)
        {
        auto const [low, high] = std::ranges::minmax_element(block, {}, [channel](Pixel const & pixel) { return pixel[channel]; });
        auto const maximum     = (*high)[channel];
        auto const minimum     = (*low)[channel];
        out[0]                 = static_cast <std::uint8_t>(maximum);
        out[1]                 = static_cast <std::uint8_t>(minimum);
        std::uint64_t indices  = 0;
        if (maximum != minimum)
            {
            // The eight-value interpolation mode also covers both authored endpoints.
            constexpr std::array <unsigned, 8> selector{0, 2, 3, 4, 5, 6, 7, 1};
            auto const                         range = maximum - minimum;
            for (unsigned i = 0; i < block . size(); ++i)
                {
                auto const position = static_cast <unsigned>(((maximum - block[i][channel]) * 7 + range / 2) / range);
                indices             |= static_cast <std::uint64_t>(selector[position]) << (3 * i);
                }
            }
        write_little_endian(out + 2, indices, 6);
        }

    inline void encode_bc7(Block const & block, std::uint8_t * out)
        {
        // BC7 mode 6 uses one RGBA endpoint pair with a shared low bit per
        // endpoint and sixteen interpolants. This encoder only emits that mode.
        constexpr std::array <int, 16> weights{0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64};
        auto                           ends = endpoints(block, 4, false);
        for (auto & endpoint : ends)
            {
            auto even = endpoint;
            auto odd  = endpoint;
            for (unsigned i = 0; i < endpoint . size(); ++i)
                {
                even[i] &= ~1;
                odd[i]  |= 1;
                }
            if (endpoint[3] == 0)
                endpoint = even;
            else if (endpoint[3] == 255)
                endpoint = odd;
            else
                endpoint = color_error(endpoint, even, 4) < color_error(endpoint, odd, 4) ? even : odd;
            }
        std::array <Pixel, weights . size()> palette{};
        for (unsigned i = 0; i < palette . size(); ++i)
            {
            for (unsigned channel = 0; channel < 4; ++channel)
                {
                palette[i][channel] = ((64 - weights[i]) * ends[0][channel] + weights[i] * ends[1][channel] + 32) / 64;
                }
            }
        std::array < unsigned, 16 > indices{};
        for (unsigned i = 0; i < block . size(); ++i)
            {
            int best = std::numeric_limits <int>::max();
            for (unsigned j = 0; j < palette . size(); ++j)
                {
                if (auto const error = color_error(block[i], palette[j], 4); error < best)
                    {
                    best       = error;
                    indices[i] = j;
                    }
                }
            }
        // The anchor texel has a three-bit index, so its high bit must be zero.
        if (indices[0] >= 8)
            {
            std::swap(ends[0], ends[1]);
            for (auto & index : indices)
                index = 15 - index;
            }
        std::ranges::fill_n(out, 16, std::uint8_t{0});
        unsigned   bit        = 0;
        auto const write_bits = [&](unsigned const value, unsigned const count)
            {
            for (unsigned i = 0; i < count; ++i, ++bit)
                {
                out[bit / 8] |= static_cast <std::uint8_t>(((value >> i) & 1) << (bit % 8));
                }
            };
        write_bits(1U << 6, 7);
        for (unsigned channel = 0; channel < 4; ++channel)
            {
            write_bits(static_cast <unsigned>(ends[0][channel]) >> 1, 7);
            write_bits(static_cast <unsigned>(ends[1][channel]) >> 1, 7);
            }
        write_bits(static_cast <unsigned>(ends[0][0]) & 1, 1);
        write_bits(static_cast <unsigned>(ends[1][0]) & 1, 1);
        for (unsigned i = 0; i < indices . size(); ++i)
            write_bits(indices[i], i == 0 ? 3 : 4);
        }

    inline void encode(
            platform::RgbaImage const & image,
            assets::TextureCompression const compression,
            std::uint8_t *              destination,
            std::size_t const           row_pitch
            )
        {
        using enum assets::TextureCompression;
        auto const increment = block_bytes(compression);
        for (unsigned row = 0; row < image . height; row += 4)
            {
            auto * out = destination + (row / 4) * row_pitch;
            for (unsigned column = 0; column < image . width; column += 4, out += increment)
                {
                Block block{};
                for (unsigned y = 0; y < 4; ++y)
                    {
                    auto const row_offset = static_cast <std::size_t>(std::min(row + y, image . height - 1)) * image . width;
                    for (unsigned x = 0; x < 4; ++x)
                        {
                        auto const offset = (row_offset + std::min(column + x, image . width - 1)) * 4;
                        std::copy_n(image . pixels . data() + offset, 4, block[y * 4 + x] . begin());
                        }
                    }
                switch (compression)
                    {
                    case BC1:
                        encode_color(block, out, std::ranges::any_of(block, [](Pixel const & pixel) { return pixel[3] < 128; }));
                        break;
                    case BC3:
                        encode_channel(block, out, 3);
                        encode_color(block, out + 8, false);
                        break;
                    case BC5:
                        encode_channel(block, out, 0);
                        encode_channel(block, out + 8, 1);
                        break;
                    case BC7:
                        encode_bc7(block, out);
                        break;
                    case None:
                        break;
                    }
                }
            }
        }
    } // namespace tajs::assets::block_compression
