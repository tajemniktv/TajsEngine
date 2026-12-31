#pragma once

#include "engine/assets/texture_product.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <stdexcept>

namespace tajs::test {
// BC3 alpha and each BC5 component use the same BC4 palette. Use rational
// weights here so offscreen checks can isolate hardware interpolation.
inline double block_channel(assets::TextureProduct const& product, unsigned mip, unsigned x, unsigned y, unsigned channel) {
    auto const&   layout = product.mips.at(mip);
    auto const    base = layout.offset + (y / 4) * layout.row_bytes + (x / 4) * 16 + channel * 8;
    double const  a = product.bytes.at(base), b = product.bytes.at(base + 1);
    std::uint64_t selectors = 0;
    for (unsigned i = 0; i < 6; ++i) {
        selectors |= std::uint64_t(product.bytes.at(base + 2 + i)) << (8 * i);
    }
    auto const   index = (selectors >> (3 * ((y % 4) * 4 + x % 4))) & 7U;
    double const steps = a > b ? 7 : 5;
    double const weight = (double(index) - 1) / steps;
    double const code = index == 0 ? a : index == 1 ? b : (a <= b && index >= 6) ? (index == 6 ? 0 : 255) : a * (1 - weight) + b * weight;
    return code / 255;
}

// Read mode 6 directly from the packed block. A single index selects
// all four components. Texel zero omits the high index bit.
inline double mode6_channel(assets::TextureProduct const& product, unsigned mip, unsigned x, unsigned y, unsigned channel) {
    auto const& layout = product.mips.at(mip);
    auto const  base = layout.offset + (y / 4) * layout.row_bytes + (x / 4) * 16;
    auto const  bits = [&](unsigned offset, unsigned width) {
        unsigned value = 0;
        for (unsigned i = 0; i < width; ++i) {
            unsigned const bit = offset + i;
            value |= ((product.bytes.at(base + bit / 8) >> (bit % 8)) & 1U) << i;
        }
        return value;
    };
    if (bits(0, 7) != 64) {
        throw std::runtime_error("Expected a mode 6 BC7 block.");
    }
    auto const           endpoint = [&](unsigned i) { return 2 * bits(7 + 14 * channel + 7 * i, 7) + bits(63 + i, 1); };
    unsigned const       texel = 4 * (y % 4) + x % 4;
    unsigned const       index = texel ? bits(64 + 4 * texel, 4) : bits(65, 3);
    constexpr std::array weights{0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64};
    double const         t = weights.at(index) / 64.;
    return std::round((1 - t) * endpoint(0) + t * endpoint(1)) / 255;
}
} // namespace tajs::test
