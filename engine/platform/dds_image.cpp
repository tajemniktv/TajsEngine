#include "engine/platform/dds_image.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <stdexcept>

namespace tajs::platform {
namespace {
using Pixel = std::array<std::uint8_t, 4>;
enum class Format { Rgb, BC1, BC2, BC3, BC4, BC5 };

std::uint32_t word(std::span<std::uint8_t const> bytes, std::size_t offset) {
    if (offset > bytes.size() || bytes.size() - offset < 4) {
        throw std::invalid_argument("Truncated DDS header.");
    }
    return std::uint32_t(bytes[offset]) | (std::uint32_t(bytes[offset + 1]) << 8U) | (std::uint32_t(bytes[offset + 2]) << 16U) |
           (std::uint32_t(bytes[offset + 3]) << 24U);
}

constexpr std::uint32_t fourcc(char a, char b, char c, char d) {
    return std::uint32_t(a) | (std::uint32_t(b) << 8U) | (std::uint32_t(c) << 16U) | (std::uint32_t(d) << 24U);
}

struct Header {
    DdsImageInfo                 info{};
    Format                       format = Format::Rgb;
    unsigned                     bits = 0, block_bytes = 0, mip_count = 1;
    std::array<std::uint32_t, 4> masks{};
    std::size_t                  offset = 128, pitch = 0;
    bool                         premultiplied = false, opaque = false, align_rows = false;
};

Header header(std::span<std::uint8_t const> bytes) {
    if (!is_dds_image(bytes) || bytes.size() < 128 || word(bytes, 4) != 124 || word(bytes, 76) != 32) {
        throw std::invalid_argument("A DDS texture requires a complete standard header.");
    }
    Header result;
    result.info.extent = {word(bytes, 16), word(bytes, 12)};
    auto const [width, height] = result.info.extent;
    if (width == 0 || height == 0 || width > 16'384 || height > 16'384) {
        throw std::invalid_argument("DDS dimensions must be between 1 and 16384 pixels.");
    }
    if ((word(bytes, 112) & 0x0020fe00U) != 0 || word(bytes, 24) > 1) {
        throw std::invalid_argument("DDS cube maps and volume textures are unsupported; import one 2D surface.");
    }
    result.mip_count = std::max(1U, word(bytes, 28));
    if (result.mip_count > static_cast<unsigned>(std::bit_width(std::max(width, height)))) {
        throw std::invalid_argument("A DDS mip count exceeds its image dimensions.");
    }
    auto const flags = word(bytes, 80);
    if ((flags & 4U) != 0) {
        auto const code = word(bytes, 84);
        switch (code) {
            case fourcc('D', 'X', 'T', '1'):
                result.format = Format::BC1;
                break;
            case fourcc('D', 'X', 'T', '2'):
                result.format = Format::BC2;
                result.premultiplied = true;
                break;
            case fourcc('D', 'X', 'T', '3'):
                result.format = Format::BC2;
                break;
            case fourcc('D', 'X', 'T', '4'):
                result.format = Format::BC3;
                result.premultiplied = true;
                break;
            case fourcc('D', 'X', 'T', '5'):
                result.format = Format::BC3;
                break;
            case fourcc('A', 'T', 'I', '1'):
            case fourcc('B', 'C', '4', 'U'):
                result.format = Format::BC4;
                break;
            case fourcc('A', 'T', 'I', '2'):
            case fourcc('B', 'C', '5', 'U'):
                result.format = Format::BC5;
                break;
            case fourcc('D', 'X', '1', '0'): {
                if (bytes.size() < 148 || word(bytes, 132) != 3 || word(bytes, 140) != 1 || (word(bytes, 136) & 4U) != 0) {
                    throw std::invalid_argument("DDS DX10 arrays, cube maps, non-2D resources, or truncated metadata are unsupported.");
                }
                result.offset = 148;
                auto const alpha_mode = word(bytes, 144) & 7U;
                if (alpha_mode > 3) {
                    throw std::invalid_argument("DDS custom alpha modes are unsupported.");
                }
                result.premultiplied = alpha_mode == 2;
                result.opaque = alpha_mode == 3;
                switch (word(bytes, 128)) {
                    case 71:
                    case 72:
                        result.format = Format::BC1;
                        break;
                    case 74:
                    case 75:
                        result.format = Format::BC2;
                        break;
                    case 77:
                    case 78:
                        result.format = Format::BC3;
                        break;
                    case 80:
                        result.format = Format::BC4;
                        break;
                    case 83:
                        result.format = Format::BC5;
                        break;
                    case 28:
                    case 29:
                        result.bits = 32;
                        result.masks = {0xff, 0xff00, 0xff0000, 0xff000000};
                        break;
                    case 87:
                    case 91:
                        result.bits = 32;
                        result.masks = {0xff0000, 0xff00, 0xff, 0xff000000};
                        break;
                    case 88:
                    case 93:
                        result.bits = 32;
                        result.masks = {0xff0000, 0xff00, 0xff, 0};
                        break;
                    case 61:
                        result.bits = 8;
                        result.masks = {0xff, 0, 0, 0};
                        result.info.channels = 1;
                        break;
                    case 49:
                        result.bits = 16;
                        result.masks = {0xff, 0xff00, 0, 0};
                        result.info.channels = 2;
                        break;
                    default:
                        throw std::invalid_argument(
                            "DDS supports BC1–BC5 UNORM or 8-bit RGB(A)/R/RG sources; BC6/BC7, signed, float, and typeless formats are unsupported.");
                }
                break;
            }
            default:
                throw std::invalid_argument(
                    "Unsupported DDS FourCC; expected DXT1–DXT5, ATI1/ATI2, BC4U/BC5U, or a supported DX10 format.");
        }
    } else if ((flags & 0x40U) != 0) {
        result.bits = word(bytes, 88);
        if (result.bits != 16 && result.bits != 24 && result.bits != 32) {
            throw std::invalid_argument("DDS RGB sources require 16, 24, or 32 bits per pixel.");
        }
        result.masks = {word(bytes, 92), word(bytes, 96), word(bytes, 100), (flags & 1U) != 0 ? word(bytes, 104) : 0U};
        if (result.masks[0] == 0 || result.masks[1] == 0 || result.masks[2] == 0) {
            throw std::invalid_argument("DDS RGB sources require valid red, green, and blue masks.");
        }
    } else {
        throw std::invalid_argument("Unsupported DDS pixel layout.");
    }
    if (result.format != Format::Rgb) {
        result.info.block_compressed = true;
        result.block_bytes = result.format == Format::BC1 || result.format == Format::BC4 ? 8 : 16;
        result.info.channels = result.format == Format::BC4 ? 1 : result.format == Format::BC5 ? 2 : 4;
    } else {
        std::uint32_t occupied = 0;
        for (auto mask : result.masks) {
            if (mask == 0) {
                continue;
            }
            auto const shifted = mask >> std::countr_zero(mask);
            if ((mask & occupied) != 0 || (shifted & (shifted + 1U)) != 0 || std::popcount(mask) > 8 ||
                (result.bits < 32 && (mask >> result.bits) != 0)) {
                throw std::invalid_argument("DDS color masks must be distinct contiguous channels of at most eight bits.");
            }
            occupied |= mask;
        }
        auto const tight = std::size_t(width) * (result.bits / 8);
        result.pitch = (word(bytes, 8) & 8U) != 0 ? word(bytes, 20) : tight;
        if (result.pitch != tight && result.pitch != (tight + 3U) / 4U * 4U) {
            throw std::invalid_argument("DDS RGB row pitch must be tight or DWORD-aligned.");
        }
        result.align_rows = result.pitch != tight;
    }
    auto        w = width, h = height;
    std::size_t offset = result.offset;
    for (unsigned level = 0; level < result.mip_count; ++level) {
        auto row = result.block_bytes ? std::size_t((w + 3U) / 4U) * result.block_bytes : std::size_t(w) * result.bits / 8;
        if (!result.block_bytes && result.align_rows) {
            row = (row + 3U) / 4U * 4U;
        }
        auto const count = row * (result.block_bytes ? (h + 3U) / 4U : h);
        if (offset > bytes.size() || count > bytes.size() - offset) {
            throw std::invalid_argument("DDS pixel or mip data is shorter than its declared dimensions.");
        }
        offset += count;
        w = std::max(1U, w / 2U);
        h = std::max(1U, h / 2U);
    }
    return result;
}

unsigned short_word(std::uint8_t const* bytes) { return unsigned(bytes[0]) | (unsigned(bytes[1]) << 8U); }

Pixel rgb565(unsigned color) {
    auto const r = (color >> 11U) & 31U, g = (color >> 5U) & 63U, b = color & 31U;
    return {static_cast<std::uint8_t>((r << 3U) | (r >> 2U)), static_cast<std::uint8_t>((g << 2U) | (g >> 4U)),
            static_cast<std::uint8_t>((b << 3U) | (b >> 2U)), 255};
}

std::array<std::uint8_t, 16> channel(std::uint8_t const* source) {
    std::array<unsigned, 8> values{source[0], source[1]};
    if (values[0] > values[1]) {
        for (unsigned i = 1; i <= 6; ++i) {
            values[i + 1] = ((7 - i) * values[0] + i * values[1]) / 7;
        }
    } else {
        for (unsigned i = 1; i <= 4; ++i) {
            values[i + 1] = ((5 - i) * values[0] + i * values[1]) / 5;
        }
        values[6] = 0;
        values[7] = 255;
    }
    std::uint64_t indices = 0;
    for (unsigned i = 0; i < 6; ++i) {
        indices |= std::uint64_t(source[i + 2]) << (i * 8U);
    }
    std::array<std::uint8_t, 16> result{};
    for (unsigned i = 0; i < 16; ++i) {
        result[i] = static_cast<std::uint8_t>(values[(indices >> (i * 3U)) & 7U]);
    }
    return result;
}

std::array<Pixel, 16> block(std::uint8_t const* source, Format format) {
    std::array<Pixel, 16> pixels{};
    if (format == Format::BC4 || format == Format::BC5) {
        auto const red = channel(source);
        auto const green = format == Format::BC5 ? channel(source + 8) : std::array<std::uint8_t, 16>{};
        for (unsigned i = 0; i < 16; ++i) {
            pixels[i] = {red[i], green[i], 0, 255};
        }
        return pixels;
    }
    auto const*          color = source + (format == Format::BC1 ? 0 : 8);
    auto const           a = short_word(color), b = short_word(color + 2);
    std::array<Pixel, 4> palette{rgb565(a), rgb565(b), Pixel{0, 0, 0, 255}, Pixel{0, 0, 0, 255}};
    bool const           transparent = format == Format::BC1 && a <= b;
    for (unsigned c = 0; c < 3; ++c) {
        palette[2][c] = static_cast<std::uint8_t>(transparent ? (unsigned(palette[0][c]) + palette[1][c]) / 2
                                                              : (2U * palette[0][c] + palette[1][c]) / 3);
        palette[3][c] = transparent ? 0 : static_cast<std::uint8_t>((unsigned(palette[0][c]) + 2U * palette[1][c]) / 3);
    }
    palette[3][3] = transparent ? 0 : 255;
    auto const alpha = format == Format::BC3 ? channel(source) : std::array<std::uint8_t, 16>{};
    for (unsigned i = 0; i < 16; ++i) {
        pixels[i] = palette[(color[4 + i / 4] >> ((i % 4) * 2U)) & 3U];
        if (format == Format::BC2) {
            pixels[i][3] = static_cast<std::uint8_t>(((source[i / 2] >> ((i % 2) * 4U)) & 15U) * 17U);
        } else if (format == Format::BC3) {
            pixels[i][3] = alpha[i];
        }
    }
    return pixels;
}
} // namespace

bool is_dds_image(std::span<std::uint8_t const> bytes) {
    return bytes.size() >= 4 && bytes[0] == 'D' && bytes[1] == 'D' && bytes[2] == 'S' && bytes[3] == ' ';
}

DdsImageInfo dds_image_info(std::span<std::uint8_t const> encoded) { return header(encoded).info; }

RgbaImage decode_dds_image(std::span<std::uint8_t const> encoded) {
    auto const info = header(encoded);
    auto const [width, height] = info.info.extent;
    RgbaImage  result{width, height, std::vector<std::uint8_t>(std::size_t(width) * height * 4)};
    auto const write = [&](unsigned x, unsigned y, Pixel pixel) {
        if (x >= width || y >= height) {
            return;
        }
        if (info.opaque) {
            pixel[3] = 255;
        } else if (info.premultiplied) {
            for (unsigned c = 0; c < 3; ++c) {
                pixel[c] = pixel[3] ? static_cast<std::uint8_t>(std::min(255U, (unsigned(pixel[c]) * 255U + pixel[3] / 2U) / pixel[3])) : 0;
            }
        }
        std::copy(pixel.begin(), pixel.end(), result.pixels.begin() + static_cast<std::ptrdiff_t>((std::size_t(y) * width + x) * 4));
    };
    if (info.block_bytes) {
        auto const row = (width + 3U) / 4U;
        for (unsigned by = 0; by < (height + 3U) / 4U; ++by) {
            for (unsigned bx = 0; bx < row; ++bx) {
                auto const pixels = block(encoded.data() + info.offset + (std::size_t(by) * row + bx) * info.block_bytes, info.format);
                for (unsigned i = 0; i < 16; ++i) {
                    write(bx * 4 + i % 4, by * 4 + i / 4, pixels[i]);
                }
            }
        }
    } else {
        for (unsigned y = 0; y < height; ++y) {
            for (unsigned x = 0; x < width; ++x) {
                auto const    offset = info.offset + std::size_t(y) * info.pitch + std::size_t(x) * info.bits / 8;
                std::uint32_t value = 0;
                for (unsigned b = 0; b < info.bits / 8; ++b) {
                    value |= std::uint32_t(encoded[offset + b]) << (b * 8U);
                }
                Pixel pixel{0, 0, 0, 255};
                for (unsigned c = 0; c < 4; ++c) {
                    auto const mask = info.masks[c];
                    if (mask) {
                        auto const shift = std::countr_zero(mask);
                        auto const maximum = mask >> shift;
                        pixel[c] = static_cast<std::uint8_t>((((value & mask) >> shift) * 255U + maximum / 2U) / maximum);
                    }
                }
                write(x, y, pixel);
            }
        }
    }
    return result;
}
} // namespace tajs::platform
