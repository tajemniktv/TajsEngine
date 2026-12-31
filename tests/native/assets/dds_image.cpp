#include "tests/support/environment.h"
#include "engine/assets/asset_database.h"
#include "engine/platform/dds_image.h"

#include <array>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
using Bytes = std::vector<std::uint8_t>;
using Pixel = std::array<std::uint8_t, 4>;

using tajs::test::require;

void put(Bytes& bytes, std::size_t offset, std::uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) {
        bytes[offset + i] = static_cast<std::uint8_t>(value >> (i * 8U));
    }
}

Bytes header(std::string_view code, unsigned width = 4, unsigned height = 4) {
    Bytes bytes(128);
    bytes[0] = 'D';
    bytes[1] = 'D';
    bytes[2] = 'S';
    bytes[3] = ' ';
    put(bytes, 4, 124);
    put(bytes, 8, 0x1007);
    put(bytes, 12, height);
    put(bytes, 16, width);
    put(bytes, 76, 32);
    put(bytes, 80, 4);
    for (unsigned i = 0; i < 4; ++i) {
        bytes[84 + i] = static_cast<std::uint8_t>(code[i]);
    }
    put(bytes, 108, 0x1000);
    return bytes;
}

Pixel pixel(tajs::platform::RgbaImage const& image, unsigned x, unsigned y = 0) {
    auto const offset = (std::size_t(y) * image.width + x) * 4;
    return {image.pixels[offset], image.pixels[offset + 1], image.pixels[offset + 2], image.pixels[offset + 3]};
}

void reject(Bytes const& bytes) {
    try {
        static_cast<void>(tajs::platform::decode_dds_image(bytes));
    } catch (std::invalid_argument const&) {
        return;
    }
    throw std::runtime_error("Invalid or unsupported DDS layout was accepted.");
}

std::array<std::uint8_t, 8> channel_block(std::uint8_t first, std::uint8_t second) {
    std::array<std::uint8_t, 8> bytes{first, second};
    std::uint64_t               indices = 0;
    for (unsigned i = 0; i < 16; ++i) {
        indices |= std::uint64_t(i % 8) << (i * 3U);
    }
    for (unsigned i = 0; i < 6; ++i) {
        bytes[i + 2] = static_cast<std::uint8_t>(indices >> (i * 8U));
    }
    return bytes;
}

void compressed() {
    constexpr std::array<std::uint8_t, 8> colors{0, 0xf8, 0x1f, 0, 0xe4, 0xe4, 0xe4, 0xe4};
    auto                                  bc1 = header("DXT1");
    bc1.insert(bc1.end(), colors.begin(), colors.end());
    auto image = tajs::platform::decode_dds_image(bc1);
    require(pixel(image, 0) == Pixel{255, 0, 0, 255} && pixel(image, 1) == Pixel{0, 0, 255, 255} &&
                pixel(image, 2) == Pixel{170, 0, 85, 255} && pixel(image, 3) == Pixel{85, 0, 170, 255},
            "BC1 endpoints and four-color interpolation must preserve RGB565 channels and selectors.");
    put(bc1, 12, 2);
    put(bc1, 16, 3);
    image = tajs::platform::decode_dds_image(bc1);
    require(image.width == 3 && image.height == 2 && image.pixels.size() == 24 && pixel(image, 2, 1) == Pixel{170, 0, 85, 255},
            "DDS partial edge blocks must clip to the top-down declared image extent.");
    bc1[128] = 0;
    bc1[129] = 0;
    bc1[130] = 255;
    bc1[131] = 255;
    bc1[132] = 255;
    image = tajs::platform::decode_dds_image(bc1);
    require(pixel(image, 0) == Pixel{0, 0, 0, 0}, "BC1's three-color mode must preserve transparent selectors.");

    auto grid = header("DXT1", 8, 8);
    for (auto endpoint : {0xf800U, 0x07e0U, 0x001fU, 0xffffU}) {
        grid.push_back(static_cast<std::uint8_t>(endpoint));
        grid.push_back(static_cast<std::uint8_t>(endpoint >> 8U));
        grid.insert(grid.end(), 6, 0);
    }
    image = tajs::platform::decode_dds_image(grid);
    require(pixel(image, 0, 0) == Pixel{255, 0, 0, 255} && pixel(image, 4, 0) == Pixel{0, 255, 0, 255} &&
                pixel(image, 0, 4) == Pixel{0, 0, 255, 255} && pixel(image, 4, 4) == Pixel{255, 255, 255, 255},
            "DDS block rows must retain left-to-right and top-to-bottom image order.");

    auto bc2 = header("DXT3");
    for (unsigned i = 0; i < 8; ++i) {
        bc2.push_back(static_cast<std::uint8_t>((i * 2) | ((i * 2 + 1) << 4U)));
    }
    bc2.insert(bc2.end(), colors.begin(), colors.end());
    image = tajs::platform::decode_dds_image(bc2);
    require(pixel(image, 0)[3] == 0 && pixel(image, 1)[3] == 17 && pixel(image, 3, 3)[3] == 255,
            "BC2 must expand every explicit four-bit alpha value.");

    // DirectXTex rounds the interpolated UNORM value 255*6/7 to nearest.
    auto       bc3 = header("DXT5");
    auto const alpha = channel_block(255, 0);
    bc3.insert(bc3.end(), alpha.begin(), alpha.end());
    bc3.insert(bc3.end(), colors.begin(), colors.end());
    image = tajs::platform::decode_dds_image(bc3);
    require(pixel(image, 0)[3] == 255 && pixel(image, 1)[3] == 0 && pixel(image, 2)[3] == 219 && pixel(image, 3, 1)[3] == 36,
            "BC3 must decode the eight-entry alpha interpolation palette.");

    auto       bc4 = header("ATI1");
    auto const red = channel_block(10, 110);
    bc4.insert(bc4.end(), red.begin(), red.end());
    image = tajs::platform::decode_dds_image(bc4);
    require(tajs::platform::dds_image_info(bc4).channels == 1 && pixel(image, 0) == Pixel{10, 0, 0, 255} &&
                pixel(image, 2) == Pixel{30, 0, 0, 255} && pixel(image, 2, 1)[0] == 0 && pixel(image, 3, 1)[0] == 255,
            "BC4 must preserve red data and both special endpoint values without inventing other channels.");
    auto       bc5 = header("ATI2");
    auto const green = channel_block(220, 80);
    bc5.insert(bc5.end(), red.begin(), red.end());
    bc5.insert(bc5.end(), green.begin(), green.end());
    image = tajs::platform::decode_dds_image(bc5);
    auto const info = tajs::platform::dds_image_info(bc5);
    require(info.channels == 2 && info.block_compressed && pixel(image, 0) == Pixel{10, 220, 0, 255} && pixel(image, 2)[1] == 200,
            "BC5 must retain independent RG channels; normal Z reconstruction belongs to the material role.");
    using namespace tajs::assets;
    Texture2DAsset texture{.image = std::make_shared<ImageAsset const>(ImageAsset{bc5})};
    set_texture_compression(texture, "automatic");
    EXPECT_EQ(texture.compression, TextureCompression::None);
    apply_texture_import_policy(texture, TextureGroup::Normal);
    EXPECT_EQ(texture.compression, TextureCompression::BC5);
    EXPECT_TRUE(normal_selection_exclusion(texture).contains("no stored Z"));
    EXPECT_THROW(set_texture_compression(texture, "normal_error"), std::invalid_argument);
    EXPECT_EQ(texture.compression, TextureCompression::BC5);
    EXPECT_FALSE(texture.compression_override);
    apply_texture_import_policy(texture, TextureGroup::Preserve);
    EXPECT_EQ(texture.compression, TextureCompression::None);
}

void raw_and_dx10() {
    auto raw = header("none", 1, 2);
    put(raw, 8, 0x100f);
    put(raw, 20, 4);
    put(raw, 80, 0x40);
    put(raw, 88, 24);
    put(raw, 92, 0xff0000);
    put(raw, 96, 0xff00);
    put(raw, 100, 0xff);
    raw.insert(raw.end(), {3, 2, 1, 99, 6, 5, 4, 88});
    auto image = tajs::platform::decode_dds_image(raw);
    require(pixel(image, 0, 0) == Pixel{1, 2, 3, 255} && pixel(image, 0, 1) == Pixel{4, 5, 6, 255},
            "DDS RGB masks, top-to-bottom rows, and DWORD row padding must decode correctly.");
    auto rgb565 = header("none", 1, 1);
    put(rgb565, 8, 0x100f);
    put(rgb565, 20, 2);
    put(rgb565, 80, 0x40);
    put(rgb565, 88, 16);
    put(rgb565, 92, 0xf800);
    put(rgb565, 96, 0x07e0);
    put(rgb565, 100, 0x001f);
    rgb565.insert(rgb565.end(), {0, 0xf8, 0});
    require(pixel(tajs::platform::decode_dds_image(rgb565), 0) == Pixel{255, 0, 0, 255},
            "DDS uncompressed RGB565 must expand narrow contiguous channel masks.");
    put(rgb565, 20, 3);
    reject(rgb565);

    auto dx10 = header("DX10", 1, 1);
    dx10.resize(148);
    put(dx10, 128, 28);
    put(dx10, 132, 3);
    put(dx10, 140, 1);
    put(dx10, 144, 2);
    dx10.insert(dx10.end(), {64, 32, 16, 128});
    image = tajs::platform::decode_dds_image(dx10);
    require(pixel(image, 0) == Pixel{128, 64, 32, 128}, "DDS DX10 premultiplied RGBA must become straight-alpha native pixels.");
    put(dx10, 144, 3);
    require(pixel(tajs::platform::decode_dds_image(dx10), 0) == Pixel{64, 32, 16, 255}, "DDS opaque alpha mode must ignore stored alpha.");
    put(dx10, 140, 2);
    reject(dx10);
    put(dx10, 140, 1);
    put(dx10, 136, 4);
    reject(dx10);
    put(dx10, 136, 0);
    put(dx10, 132, 4);
    reject(dx10);
    put(dx10, 132, 3);
    put(dx10, 128, 98);
    reject(dx10);
    dx10.resize(164, 0);
    put(dx10, 144, 0);
    // Mode 6 with black endpoints and no p-bits.
    put(dx10, 148, 64);
    require(pixel(tajs::platform::decode_dds_image(dx10), 0) == Pixel{0, 0, 0, 0}, "BC7 DX10 mode 6 must decode.");

    auto mip = header("DXT1");
    put(mip, 28, 2);
    mip.resize(128 + 16);
    require(tajs::platform::decode_dds_image(mip).pixels.size() == 64, "DDS must validate source mip chains and decode only mip zero.");
    mip.pop_back();
    reject(mip);
    put(mip, 28, 32);
    reject(mip);
    raw[96] = 0xff;
    reject(raw);
}

void malformed() {
    require(!tajs::platform::is_dds_image({}), "An empty buffer is not DDS.");
    reject({});
    reject(header("DXT1"));
    reject(header("DXT1", 16384, 16384));
    reject(header("DXT1", 16385, 4));
    auto broken = header("BC5S");
    broken.resize(144);
    reject(broken);
    broken = header("DXT1");
    broken.resize(136);
    put(broken, 112, 0x200);
    reject(broken);
    put(broken, 112, 0);
    put(broken, 24, 2);
    reject(broken);
    put(broken, 24, 0);
    put(broken, 76, 31);
    reject(broken);
}
} // namespace

TEST(AssetsDdsImage, Compressed) { compressed(); }

TEST(AssetsDdsImage, RawAndDx10) { raw_and_dx10(); }

TEST(AssetsDdsImage, Malformed) { malformed(); }
