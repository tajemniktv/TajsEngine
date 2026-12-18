#pragma once

#include "engine/assets/surface_material.h"
#include "engine/platform/image.h"

#include "engine/core/tasks.h"
#include <DirectXTex.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <vector>
namespace tajs::assets::block_compression {
using Pixel = std::array<int, 4>;
using Block = std::array<Pixel, 16>;

inline int color_error(Pixel const& left, Pixel const& right, unsigned const channels) {
    int error = 0;
    for (unsigned i = 0; i < channels; ++i) {
        auto const difference = left[i] - right[i];
        error += difference * difference;
    }
    return error;
}

inline std::array<Pixel, 2> endpoints(Block const& block) {
    // Two sweeps provide a color axis without a per-block endpoint search.
    auto const farthest = [&](Pixel const& reference) -> Pixel const& {
        auto const* endpoint = &block.front();
        int         best = -1;
        for (auto const& pixel : block) {
            if (auto const distance = color_error(reference, pixel, 4); distance > best) {
                best = distance;
                endpoint = &pixel;
            }
        }
        return *endpoint;
    };
    auto const& a = farthest(block.front());
    return {a, farthest(a)};
}

inline void encode_bc7(Block const& block, std::uint8_t* out) {
    // BC7 mode 6 uses one RGBA endpoint pair with a shared low bit per
    // endpoint and sixteen interpolants. This encoder only emits that mode.
    constexpr std::array<int, 16> weights{0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64};
    auto                          ends = endpoints(block);
    for (auto& endpoint : ends) {
        auto even = endpoint;
        auto odd = endpoint;
        for (unsigned i = 0; i < endpoint.size(); ++i) {
            even[i] &= ~1;
            odd[i] |= 1;
        }
        if (endpoint[3] == 0) {
            endpoint = even;
        } else if (endpoint[3] == 255) {
            endpoint = odd;
        } else {
            endpoint = color_error(endpoint, even, 4) < color_error(endpoint, odd, 4) ? even : odd;
        }
    }
    std::array<Pixel, weights.size()> palette{};
    for (unsigned i = 0; i < palette.size(); ++i) {
        for (unsigned channel = 0; channel < 4; ++channel) {
            palette[i][channel] = ((64 - weights[i]) * ends[0][channel] + weights[i] * ends[1][channel] + 32) / 64;
        }
    }
    std::array<unsigned, 16> indices{};
    for (unsigned i = 0; i < block.size(); ++i) {
        int best = std::numeric_limits<int>::max();
        for (unsigned j = 0; j < palette.size(); ++j) {
            if (auto const error = color_error(block[i], palette[j], 4); error < best) {
                best = error;
                indices[i] = j;
            }
        }
    }
    // The anchor texel has a three-bit index, so its high bit must be zero.
    if (indices[0] >= 8) {
        std::swap(ends[0], ends[1]);
        for (auto& index : indices) {
            index = 15 - index;
        }
    }
    std::ranges::fill_n(out, 16, std::uint8_t{0});
    unsigned   bit = 0;
    auto const write_bits = [&](unsigned const value, unsigned const count) {
        for (unsigned i = 0; i < count; ++i, ++bit) {
            out[bit / 8] |= static_cast<std::uint8_t>(((value >> i) & 1) << (bit % 8));
        }
    };
    write_bits(1U << 6, 7);
    for (unsigned channel = 0; channel < 4; ++channel) {
        write_bits(static_cast<unsigned>(ends[0][channel]) >> 1, 7);
        write_bits(static_cast<unsigned>(ends[1][channel]) >> 1, 7);
    }
    write_bits(static_cast<unsigned>(ends[0][0]) & 1, 1);
    write_bits(static_cast<unsigned>(ends[1][0]) & 1, 1);
    for (unsigned i = 0; i < indices.size(); ++i) {
        write_bits(indices[i], i == 0 ? 3 : 4);
    }
}

inline void encode_mode6(platform::RgbaImage const& image, uint8_t* destination, size_t row_pitch) {
    constexpr auto increment = 16;
    for (unsigned row = 0; row < image.height; row += 4) {
        auto* out = destination + (row / 4) * row_pitch;
        for (unsigned column = 0; column < image.width; column += 4, out += increment) {
            Block block{};
            for (unsigned y = 0; y < 4; ++y) {
                auto const row_offset = static_cast<std::size_t>(std::min(row + y, image.height - 1)) * image.width;
                for (unsigned x = 0; x < 4; ++x) {
                    auto const offset = (row_offset + std::min(column + x, image.width - 1)) * 4;
                    std::copy_n(image.pixels.data() + offset, 4, block[y * 4 + x].begin());
                }
            }
            encode_bc7(block, out);
        }
    }
}
inline DXGI_FORMAT format(TextureCompression compression) {
    using enum TextureCompression;
    switch (compression) {
        case BC1:
            return DXGI_FORMAT_BC1_UNORM;
        case BC3:
            return DXGI_FORMAT_BC3_UNORM;
        case BC4:
            return DXGI_FORMAT_BC4_UNORM;
        case BC5MetallicRoughness:
        case BC5:
            return DXGI_FORMAT_BC5_UNORM;
        case BC7:
            return DXGI_FORMAT_BC7_UNORM;
        case None:
            return DXGI_FORMAT_R8G8B8A8_UNORM;
    }
    throw std::invalid_argument("Invalid texture compression");
}
inline size_t block_bytes(TextureCompression compression) { return DirectX::BytesPerBlock(format(compression)); }
inline void encode(platform::RgbaImage const& image, TextureCompression compression, uint8_t* destination, size_t row_pitch) {
    if (compression == TextureCompression::BC7) {
        encode_mode6(image, destination, row_pitch);
        return;
    }
    // Partition at block boundaries. DirectXTex's OpenMP pool stays disabled.
    unsigned const   stripes = std::min(6U, 1U + image.width * image.height / 32768U);
    unsigned const   rows = (image.height + 3) / 4;
    std::atomic_uint index{};
    core::parallel_invoke(std::min(rows, stripes), [&] {
        unsigned const i = index++;
        auto const     begin = rows * i / std::min(rows, stripes);
        auto const     end = rows * (i + 1) / std::min(rows, stripes);
        size_t const   pitch = image.width * 4U;
        auto const     height = std::min(image.height, 4 * end) - 4 * begin;
        DirectX::Image input{image.width, height,         DXGI_FORMAT_R8G8B8A8_UNORM,
                             pitch,       height * pitch, const_cast<uint8_t*>(image.pixels.data()) + 4 * begin * pitch};
        // Explicit component extraction avoids treating packed data as luminance.
        // Metallic-roughness stores source G,B in the two BC5 planes.
        std::vector<uint8_t> channels;
        if (compression == TextureCompression::BC4 || compression == TextureCompression::BC5MetallicRoughness) {
            bool const pair = compression == TextureCompression::BC5MetallicRoughness;
            auto const count = pair ? 2U : 1U;
            channels.resize(height * image.width * count);
            for (size_t pixel = 0; pixel < channels.size() / count; ++pixel) {
                channels[pixel * count] = input.pixels[4 * pixel + (pair ? 1 : 0)];
                if (pair)
                    channels[pixel * count + 1] = input.pixels[4 * pixel + 2];
            }
            input = {image.width,         height,          pair ? DXGI_FORMAT_R8G8_UNORM : DXGI_FORMAT_R8_UNORM,
                     image.width * count, channels.size(), channels.data()};
        }
        DirectX::ScratchImage output;
        if (FAILED(DirectX::Compress(input, format(compression), DirectX::TEX_COMPRESS_DEFAULT, .5F, output)) ||
            output.GetPixelsSize() != row_pitch * (end - begin))
            throw std::runtime_error("DirectXTex compression failed");
        std::memcpy(destination + row_pitch * begin, output.GetPixels(), output.GetPixelsSize());
    });
}
}
