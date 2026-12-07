#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace tajs::core {
struct RgbaImage {
    unsigned                  width = 0;
    unsigned                  height = 0;
    std::vector<std::uint8_t> pixels;
};

// Byte layout of one tightly packed texture level, including block rows.
struct TextureMip {
    unsigned    width;
    unsigned    height;
    unsigned    row_bytes;
    unsigned    row_count;
    std::size_t offset;
};

struct LinearImage {
    unsigned           width = 0;
    unsigned           height = 0;
    std::vector<float> pixels;
};

} // namespace tajs::core
