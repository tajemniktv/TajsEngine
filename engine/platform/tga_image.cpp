#include "engine/platform/tga_image.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string_view>

namespace tajs::platform {
namespace {
using Pixel = std::array<std::uint8_t, 4>;

constexpr unsigned maximum_extent = 16'384U;

bool valid_extent(ImageExtent extent) {
    return extent.width > 0U && extent.height > 0U && extent.width <= maximum_extent && extent.height <= maximum_extent;
}

unsigned word(std::span<std::uint8_t const> bytes, std::size_t offset) {
    if (offset > bytes.size() || bytes.size() - offset < 2) {
        throw std::invalid_argument("Truncated TGA header or color value.");
    }
    return unsigned(bytes[offset]) | (unsigned(bytes[offset + 1]) << 8U);
}

std::uint32_t dword(std::span<std::uint8_t const> bytes, std::size_t offset) {
    return std::uint32_t(word(bytes, offset)) | (std::uint32_t(word(bytes, offset + 2)) << 16U);
}

struct Header {
    ImageExtent extent;
    unsigned    type = 0, depth = 0, attributes = 0, palette_start = 0, palette_count = 0, palette_depth = 0;
    std::size_t offset = 0, data_end = 0;
    bool        right = false, top = false, rle = false, palette = false, grayscale = false, premultiplied = false;
};

Header header(std::span<std::uint8_t const> bytes) {
    if (bytes.size() < 18) {
        throw std::invalid_argument("A texture image must contain a PNG, JPEG, or complete TGA header.");
    }
    Header result;
    result.extent = {word(bytes, 12), word(bytes, 14)};
    result.type = bytes[2];
    result.depth = bytes[16];
    result.attributes = bytes[17] & 15U;
    result.right = (bytes[17] & 16U) != 0;
    result.top = (bytes[17] & 32U) != 0;
    result.rle = result.type >= 9;
    auto const base_type = result.rle ? result.type - 8 : result.type;
    result.palette = base_type == 1;
    result.grayscale = base_type == 3;
    result.palette_start = word(bytes, 3);
    result.palette_count = word(bytes, 5);
    result.palette_depth = bytes[7];
    result.offset = 18U + bytes[0];
    result.data_end = bytes.size();
    if (base_type < 1 || base_type > 3 || bytes[1] != (result.palette ? 1U : 0U) || (bytes[17] & 192U) != 0U) {
        throw std::invalid_argument("Unsupported TGA image type, color-map mode, or interleaving.");
    }
    if (!valid_extent(result.extent)) {
        throw std::invalid_argument("A TGA image must have dimensions between 1 and 16384 pixels.");
    }
    auto const color_depth = [](unsigned depth) { return depth == 15 || depth == 16 || depth == 24 || depth == 32; };
    if (result.palette) {
        if ((result.depth != 8 && result.depth != 16) || !color_depth(result.palette_depth) || result.palette_count == 0 ||
            result.palette_start + result.palette_count > (1U << result.depth)) {
            throw std::invalid_argument("Invalid TGA color map or palette index width.");
        }
    } else if (result.grayscale ? result.depth != 8 && result.depth != 16 : !color_depth(result.depth)) {
        throw std::invalid_argument("Unsupported TGA pixel depth.");
    }
    auto const stored_depth = result.palette ? result.palette_depth : result.depth;
    auto const expected_attributes = stored_depth == 32 || (result.grayscale && stored_depth == 16) ? 8U : stored_depth == 16 ? 1U : 0U;
    if (result.attributes != 0 && result.attributes != expected_attributes) {
        throw std::invalid_argument("TGA alpha precision does not match its pixel format.");
    }
    constexpr std::string_view signature = "TRUEVISION-XFILE.";
    if (bytes.size() >= 26 && std::equal(signature.begin(), signature.end(), bytes.end() - 18) && bytes.back() == 0) {
        auto const footer = bytes.size() - 26;
        result.data_end = footer;
        auto const extension = dword(bytes, footer);
        auto const developer = dword(bytes, footer + 4);
        for (auto const offset : {extension, developer}) {
            if (offset != 0) {
                if (offset < result.offset || offset >= footer) {
                    throw std::invalid_argument("Invalid TGA metadata offset.");
                }
                result.data_end = std::min(result.data_end, std::size_t(offset));
            }
        }
        if (extension != 0) {
            if (footer - extension < 495 || word(bytes, extension) < 495 || word(bytes, extension) > footer - extension) {
                throw std::invalid_argument("Truncated TGA extension area.");
            }
            auto const alpha_type = bytes[extension + 494];
            if (alpha_type > 4) {
                throw std::invalid_argument("Unsupported TGA alpha attribute type.");
            }
            if (alpha_type <= 1) {
                result.attributes = 0;
            } else {
                if (expected_attributes == 0) {
                    throw std::invalid_argument("TGA extension declares alpha without an alpha-capable pixel format.");
                }
                result.attributes = expected_attributes;
            }
            result.premultiplied = alpha_type == 4;
        }
    }
    auto const palette_bytes = std::size_t(result.palette_count) * ((result.palette_depth + 7U) / 8U);
    if (result.offset > result.data_end || (result.palette && palette_bytes > result.data_end - result.offset)) {
        throw std::invalid_argument("Truncated TGA image ID or color map.");
    }
    return result;
}

Pixel read_color(std::span<std::uint8_t const> bytes, std::size_t& offset, unsigned depth, bool grayscale, bool alpha) {
    auto const count = (depth + 7U) / 8U;
    if (offset > bytes.size() || count > bytes.size() - offset) {
        throw std::invalid_argument("Truncated TGA pixel data.");
    }
    Pixel result{0, 0, 0, 255};
    if (grayscale) {
        result[0] = result[1] = result[2] = bytes[offset];
        if (depth == 16 && alpha) {
            result[3] = bytes[offset + 1];
        }
    } else if (depth <= 16) {
        auto const value = word(bytes, offset);
        auto const expand = [](unsigned channel) { return std::uint8_t((channel << 3U) | (channel >> 2U)); };
        result = {expand((value >> 10U) & 31U), expand((value >> 5U) & 31U), expand(value & 31U),
                  std::uint8_t(alpha && !(value & 32768U) ? 0 : 255)};
    } else {
        result = {bytes[offset + 2], bytes[offset + 1], bytes[offset], std::uint8_t(depth == 32 && alpha ? bytes[offset + 3] : 255)};
    }
    offset += count;
    return result;
}
} // namespace

ImageExtent tga_image_dimensions(std::span<std::uint8_t const> encoded) { return header(encoded).extent; }

RgbaImage decode_tga_image(std::span<std::uint8_t const> encoded) {
    auto const         info = header(encoded);
    auto               bytes = encoded.first(info.data_end);
    auto               offset = info.offset;
    std::vector<Pixel> palette;
    if (info.palette) {
        palette.reserve(info.palette_count);
        for (unsigned index = 0; index < info.palette_count; ++index) {
            palette.push_back(read_color(bytes, offset, info.palette_depth, false, info.attributes != 0));
        }
    }
    auto const pixel_count = std::size_t(info.extent.width) * info.extent.height;
    auto const pixel_bytes = (info.depth + 7U) / 8U;
    auto const available = bytes.size() - offset;
    if ((!info.rle && pixel_count > available / pixel_bytes) ||
        (info.rle && (pixel_count + 127U) / 128U > available / (pixel_bytes + 1U))) {
        throw std::invalid_argument("TGA image data is too short for its declared dimensions.");
    }
    RgbaImage  result{info.extent.width, info.extent.height, std::vector<std::uint8_t>(pixel_count * 4)};
    auto const read = [&]() {
        if (!info.palette) {
            return read_color(bytes, offset, info.depth, info.grayscale, info.attributes != 0);
        }
        if (offset >= bytes.size()) {
            throw std::invalid_argument("Truncated TGA palette indices.");
        }
        auto const index = info.depth == 16 ? word(bytes, offset) : unsigned(bytes[offset]);
        offset += info.depth / 8;
        if (index < info.palette_start || index - info.palette_start >= palette.size()) {
            throw std::invalid_argument("TGA palette index is outside its color map.");
        }
        return palette[index - info.palette_start];
    };
    auto const write = [&](std::size_t index, Pixel pixel) {
        auto x = index % result.width;
        auto y = index / result.width;
        if (info.right) {
            x = result.width - 1 - x;
        }
        if (!info.top) {
            y = result.height - 1 - y;
        }
        if (info.premultiplied) {
            for (unsigned channel = 0; channel < 3; ++channel) {
                pixel[channel] = pixel[3] ? std::uint8_t(std::min(255U, (unsigned(pixel[channel]) * 255U + pixel[3] / 2U) / pixel[3])) : 0;
            }
        }
        std::copy(pixel.begin(), pixel.end(), result.pixels.begin() + static_cast<std::ptrdiff_t>((y * result.width + x) * 4));
    };
    std::size_t written = 0;
    while (written < pixel_count) {
        unsigned count = 1;
        bool     repeated = false;
        if (info.rle) {
            if (offset >= bytes.size()) {
                throw std::invalid_argument("Truncated TGA RLE packet.");
            }
            auto const packet = bytes[offset++];
            count = (packet & 127U) + 1U;
            repeated = (packet & 128U) != 0;
        }
        if (count > pixel_count - written) {
            throw std::invalid_argument("A TGA RLE packet exceeds the declared image bounds.");
        }
        auto const pixel = repeated ? read() : Pixel{};
        for (unsigned index = 0; index < count; ++index) {
            write(written++, repeated ? pixel : read());
        }
    }
    return result;
}
std::vector<std::uint8_t> encode_rgba_tga(ImageExtent extent, std::span<std::uint8_t const> values) {
    if (!valid_extent(extent) || values.size() != static_cast<std::size_t>(extent.width) * extent.height * 4U)
        throw std::invalid_argument("RGBA image dimensions and samples disagree.");
    std::vector<std::uint8_t> bytes(18U, 0U);
    bytes[2] = 2U;
    bytes[12] = static_cast<std::uint8_t>(extent.width);
    bytes[13] = static_cast<std::uint8_t>(extent.width >> 8U);
    bytes[14] = static_cast<std::uint8_t>(extent.height);
    bytes[15] = static_cast<std::uint8_t>(extent.height >> 8U);
    bytes[16] = 32U;
    bytes[17] = 0x28U;
    for (std::size_t i = 0U; i < values.size(); i += 4U)
        bytes.insert(bytes.end(), {values[i + 2U], values[i + 1U], values[i], values[i + 3U]});
    return bytes;
}
std::vector<std::uint8_t> encode_grayscale_tga(ImageExtent extent, std::span<std::uint8_t const> values) {
    if (!valid_extent(extent)) {
        throw std::invalid_argument("A TGA image must have dimensions between 1 and 16384 pixels.");
    }
    if (values.size() != static_cast<std::size_t>(extent.width) * extent.height) {
        throw std::invalid_argument("Grayscale image dimensions and samples disagree.");
    }
    std::vector<std::uint8_t> bytes(18U, 0U);
    bytes[2] = 3U; // Uncompressed grayscale.
    bytes[12] = static_cast<std::uint8_t>(extent.width);
    bytes[13] = static_cast<std::uint8_t>(extent.width >> 8U);
    bytes[14] = static_cast<std::uint8_t>(extent.height);
    bytes[15] = static_cast<std::uint8_t>(extent.height >> 8U);
    bytes[16] = 8U;
    bytes[17] = 0x20U; // Top-left origin, matching the mesh UV convention.
    bytes.insert(bytes.end(), values.begin(), values.end());
    return bytes;
}
} // namespace tajs::platform
