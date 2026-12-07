#pragma once

#include <cstdint>
#include <vector>

namespace tajs::core {
struct RgbaImage {
    unsigned                  width = 0;
    unsigned                  height = 0;
    std::vector<std::uint8_t> pixels;
};

struct LinearImage {
    unsigned           width = 0;
    unsigned           height = 0;
    std::vector<float> pixels;
};

} // namespace tajs::core
