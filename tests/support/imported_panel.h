#pragma once
#include "engine/core/image_pixels.h"
#include <array>

namespace tajs::test {
using PanelPixel = std::array<std::uint8_t, 4>;
enum class Panel { Original, Mask, Normal, Occlusion, Reflected, Odd };

// Constants from the source PNGs, not from resolved engine materials.
inline PanelPixel panel_pixel(Panel variant, unsigned image, unsigned x, unsigned y) {
    if (image == 0) {
        auto color = y < 4 ? PanelPixel{224, 42, 33, 255} : PanelPixel{24, 165, 102, 255};
        if ((x >= 6 && x < 10 && y >= 2 && y < 6) || (variant == Panel::Mask && x < 4 && y < 2)) {
            color[3] = 0;
        }
        return color;
    }
    if (image == 1) {
        if (variant == Panel::Odd) {
            return {static_cast<std::uint8_t>(20 + (7 * x + 13 * y) % 216), static_cast<std::uint8_t>(x % 4 == 0 ? 216 : 24),
                    static_cast<std::uint8_t>(32 + 5 * y), 255};
        }
        return {static_cast<std::uint8_t>(variant == Panel::Occlusion ? 20 + 7 * x + 13 * y : 205),
                static_cast<std::uint8_t>(y < 4 ? 52 : 202), static_cast<std::uint8_t>(x < 8 ? 183 : 35), 255};
    }
    if (image == 3)
        return y == 0 ? PanelPixel{90, 150, 220, 255} : PanelPixel{0, 0, 0, 255};
    auto const red = static_cast<std::uint8_t>(x < 8 ? 158 : 98);
    if (variant == Panel::Normal) {
        return {red, static_cast<std::uint8_t>(y < 4 ? 204 : 51), 225, 255};
    }
    return {red, 128, 251, 255};
}

inline core::RgbaImage panel_image(Panel variant, unsigned index) {
    bool const      odd = variant == Panel::Odd && index == 1;
    core::RgbaImage image{odd ? 129U : 16U, odd ? 32U : 8U, {}};
    for (unsigned y = 0; y < image.height; ++y) {
        for (unsigned x = 0; x < image.width; ++x) {
            image.pixels.append_range(panel_pixel(variant, index, x, y));
        }
    }
    return image;
}

} // namespace tajs::test
