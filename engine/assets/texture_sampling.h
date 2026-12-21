#pragma once

#include "engine/assets/surface_material.h"

#include <algorithm>
#include <cmath>
#include <concepts>
#include <cstdint>

namespace tajs::assets {
// Sample a scalar from a nonempty image at finite, already transformed UVs.
// The reader supplies the channel in the space where it should be filtered.
template <std::floating_point Coord, class Read>
float sample_scalar_base_level(TextureBinding const& binding, unsigned width, unsigned height, Coord u, Coord v, Read read) {
    bool const nearest = binding.sampling.magnification == TextureFilter::Nearest;
    auto const coordinate = [nearest](Coord value, unsigned extent, TextureAddress mode) {
        // Keep the caller's precision through the multiply before floor.
        // Picking matches shader floats, while displacement uses doubles.
        double scaled = value * static_cast<Coord>(extent);
        if (std::abs(scaled) >= 0x1p52) {
            // Bound extreme UVs before integer conversion. Reduce by whole
            // periods only, since mirror reflection must follow texel selection.
            auto const bounded = mode == TextureAddress::Clamp ? std::clamp(value, Coord{0}, Coord{1}) : std::fmod(value, Coord{2});
            scaled = static_cast<double>(bounded) * extent;
        }
        return scaled - (nearest ? 0. : .5);
    };
    auto const address = [](std::int64_t index, std::int64_t extent, TextureAddress mode) {
        if (mode == TextureAddress::Clamp) {
            return static_cast<unsigned>(std::clamp(index, std::int64_t{0}, extent - 1));
        }
        auto const period = mode == TextureAddress::Mirror ? 2 * extent : extent;
        index %= period;
        if (index < 0) {
            index += period;
        }
        return static_cast<unsigned>(index < extent ? index : period - index - 1);
    };
    auto const x = coordinate(u, width, binding.address_u);
    auto const y = coordinate(v, height, binding.address_v);
    auto const ix = static_cast<std::int64_t>(std::floor(x));
    auto const iy = static_cast<std::int64_t>(std::floor(y));
    auto const left = address(ix, width, binding.address_u);
    auto const top = address(iy, height, binding.address_v);
    if (nearest) {
        return read(left, top);
    }
    auto const right = address(ix + 1, width, binding.address_u);
    auto const bottom = address(iy + 1, height, binding.address_v);
    auto const fx = static_cast<float>(x - static_cast<double>(ix));
    auto const fy = static_cast<float>(y - static_cast<double>(iy));
    return std::lerp(std::lerp(read(left, top), read(right, top), fx), std::lerp(read(left, bottom), read(right, bottom), fx), fy);
}
} // namespace tajs::assets
