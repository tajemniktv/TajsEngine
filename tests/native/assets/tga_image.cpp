#include "tests/support/environment.h"
#include "engine/platform/tga_image.h"

#include <array>
#include <cstdint>
#include <iostream>
#include <span>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
using Bytes = std::vector<std::uint8_t>;
using Pixel = std::array<std::uint8_t, 4>;

using tajs::test::require;

Bytes header(unsigned type, unsigned depth, unsigned width, unsigned height, unsigned descriptor = 32) {
    Bytes bytes(18);
    bytes[2] = static_cast<std::uint8_t>(type);
    bytes[12] = static_cast<std::uint8_t>(width);
    bytes[13] = static_cast<std::uint8_t>(width >> 8U);
    bytes[14] = static_cast<std::uint8_t>(height);
    bytes[15] = static_cast<std::uint8_t>(height >> 8U);
    bytes[16] = static_cast<std::uint8_t>(depth);
    bytes[17] = static_cast<std::uint8_t>(descriptor);
    return bytes;
}

void check(std::span<std::uint8_t const> bytes, unsigned width, unsigned height, std::span<Pixel const> expected) {
    auto const size = tajs::platform::tga_image_dimensions(bytes);
    auto const image = tajs::platform::decode_tga_image(bytes);
    require(size.width == width && size.height == height && image.width == width && image.height == height,
            "TGA header and decoded dimensions must agree.");
    require(image.pixels.size() == expected.size() * 4, "TGA output must contain exactly one RGBA value per pixel.");
    for (std::size_t i = 0; i < expected.size(); ++i) {
        for (unsigned channel = 0; channel < 4; ++channel) {
            require(image.pixels[i * 4 + channel] == expected[i][channel], "TGA pixels must retain channel, origin, and alpha semantics.");
        }
    }
}

void rejected(Bytes const& bytes, std::string_view message) {
    try {
        static_cast<void>(tajs::platform::decode_tga_image(bytes));
    } catch (std::invalid_argument const&) {
        return;
    }
    throw std::runtime_error(std::string(message));
}

void color_and_origins() {
    constexpr std::array<Pixel, 4> pixels{{{255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}, {255, 255, 255, 255}}};
    for (unsigned descriptor : {0U, 16U, 32U, 48U}) {
        auto bytes = header(2, 24, 2, 2, descriptor);
        bytes[0] = 3;
        bytes.insert(bytes.end(), {'i', 'd', '!'});
        for (unsigned y = 0; y < 2; ++y) {
            for (unsigned x = 0; x < 2; ++x) {
                auto const row = (descriptor & 32U) != 0 ? y : 1 - y;
                auto const column = (descriptor & 16U) != 0 ? 1 - x : x;
                auto const p = pixels[row * 2 + column];
                bytes.insert(bytes.end(), {p[2], p[1], p[0]});
            }
        }
        check(bytes, 2, 2, pixels);
    }
    auto alpha = header(2, 32, 1, 1, 40);
    alpha.insert(alpha.end(), {30, 20, 10, 70});
    check(alpha, 1, 1, std::array<Pixel, 1>{{{10, 20, 30, 70}}});
    alpha[17] = 32;
    check(alpha, 1, 1, std::array<Pixel, 1>{{{10, 20, 30, 255}}});

    auto packed = header(2, 16, 2, 1, 33);
    packed.insert(packed.end(), {0, 0xfc, 0xe0, 0x03});
    check(packed, 2, 1, std::array<Pixel, 2>{{{255, 0, 0, 255}, {0, 255, 0, 0}}});
    auto gray = header(3, 16, 2, 1, 40);
    gray.insert(gray.end(), {12, 34, 56, 78});
    check(gray, 2, 1, std::array<Pixel, 2>{{{12, 12, 12, 34}, {56, 56, 56, 78}}});
}

void palette_and_rle() {
    auto indexed = header(1, 8, 2, 1);
    indexed[1] = 1;
    indexed[3] = 17;
    indexed[5] = 2;
    indexed[7] = 24;
    indexed.insert(indexed.end(), {0, 0, 255, 255, 0, 0, 18, 17});
    check(indexed, 2, 1, std::array<Pixel, 2>{{{0, 0, 255, 255}, {255, 0, 0, 255}}});
    indexed.back() = 16;
    rejected(indexed, "Palette indices below the color-map origin must fail.");
    indexed.back() = 19;
    rejected(indexed, "Palette indices beyond the color-map end must fail.");

    auto rle = header(10, 24, 3, 2);
    rle.insert(rle.end(), {0x82, 0, 0, 255, 0x02, 0, 255, 0, 255, 0, 0, 255, 255, 255});
    check(rle, 3, 2,
          std::array<Pixel, 6>{
              {{255, 0, 0, 255}, {255, 0, 0, 255}, {255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}, {255, 255, 255, 255}}});
    auto gray_rle = header(11, 8, 2, 1);
    gray_rle.insert(gray_rle.end(), {0x81, 123});
    check(gray_rle, 2, 1, std::array<Pixel, 2>{{{123, 123, 123, 255}, {123, 123, 123, 255}}});
    gray_rle[18] = 0x82;
    rejected(gray_rle, "A TGA RLE run must not overrun the declared image size.");
    rle.pop_back();
    rejected(rle, "A truncated TGA raw RLE packet must fail.");
}

void metadata_alpha() {
    auto bytes = header(2, 32, 1, 1, 40);
    bytes.insert(bytes.end(), {10, 25, 50, 128});
    auto const extension = bytes.size();
    bytes.resize(bytes.size() + 495);
    bytes[extension] = 0xef;
    bytes[extension + 1] = 1;
    bytes[extension + 494] = 4;
    auto const footer = bytes.size();
    bytes.resize(bytes.size() + 8);
    bytes[footer] = static_cast<std::uint8_t>(extension);
    constexpr std::string_view signature = "TRUEVISION-XFILE.";
    bytes.insert(bytes.end(), signature.begin(), signature.end());
    bytes.push_back(0);
    check(bytes, 1, 1, std::array<Pixel, 1>{{{100, 50, 20, 128}}});
    bytes[extension + 494] = 0;
    check(bytes, 1, 1, std::array<Pixel, 1>{{{50, 25, 10, 255}}});
    bytes[extension + 494] = 3;
    bytes[17] = 32;
    check(bytes, 1, 1, std::array<Pixel, 1>{{{50, 25, 10, 128}}});
    bytes[extension + 494] = 8;
    rejected(bytes, "Unknown TGA alpha modes must fail.");
    bytes[extension + 494] = 3;
    bytes[footer] = 1;
    rejected(bytes, "TGA metadata must not overlap its header.");
    bytes[footer] = static_cast<std::uint8_t>(extension);
    bytes[extension] = 0;
    bytes[extension + 1] = 0;
    rejected(bytes, "A short TGA extension declaration must fail.");
}

void malformed() {
    rejected({}, "An empty TGA must fail.");
    rejected(header(0, 24, 1, 1), "A TGA without image data must fail.");
    rejected(header(2, 24, 0, 1), "Zero TGA dimensions must fail.");
    rejected(header(2, 24, 16385, 1), "Oversized TGA dimensions must fail.");
    rejected(header(2, 24, 16384, 16384), "A huge truncated TGA must fail before allocating its output.");
    rejected(header(10, 32, 16384, 16384), "A huge truncated RLE TGA must fail before allocating its output.");
    auto bytes = header(2, 24, 1, 1, 96);
    bytes.insert(bytes.end(), {0, 0, 0});
    rejected(bytes, "Interleaved TGA images must fail explicitly.");
    bytes[17] = 40;
    rejected(bytes, "TGA alpha precision must match the color format.");
    bytes[17] = 32;
    bytes[0] = 255;
    rejected(bytes, "A TGA ID must fit its source buffer.");
}
} // namespace

TEST(AssetsTgaImage, ColorAndOrigins) { color_and_origins(); }

TEST(AssetsTgaImage, PaletteAndRle) { palette_and_rle(); }

TEST(AssetsTgaImage, MetadataAlpha) { metadata_alpha(); }

TEST(AssetsTgaImage, Malformed) { malformed(); }

TEST(AssetsTgaImage, GrayscaleEncoderUsesDecoderExtent) {
    using namespace tajs::platform;
    Bytes const values(16'384U, 125U);
    auto const  encoded = encode_grayscale_tga({16'384U, 1U}, values);
    auto const  image = decode_tga_image(encoded);
    ASSERT_EQ(image.width, values.size());
    ASSERT_EQ(image.height, 1U);
    EXPECT_EQ(image.pixels.front(), 125U);
    EXPECT_EQ(image.pixels.back(), 255U);

    Bytes const oversized(16'385U, 125U);
    EXPECT_THROW(encode_grayscale_tga({16'385U, 1U}, oversized), std::invalid_argument);
    EXPECT_THROW(encode_grayscale_tga({1U, 16'385U}, oversized), std::invalid_argument);
}
