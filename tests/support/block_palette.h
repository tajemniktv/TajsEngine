#pragma once

#include "engine/assets/texture_product.h"

#include <cstdint>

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

} // namespace tajs::test
