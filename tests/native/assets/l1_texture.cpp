#include "engine/assets/native_import.h"
#include "engine/assets/texture_product.h"
#include "engine/project/native_project.h"
#include "tests/support/environment.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>

namespace {
using namespace tajs;
using namespace tajs::assets;

// Independent PNG fixture. Four unfiltered RGBA16 scanlines, big-endian
// samples. B straddles the low-byte boundary and A includes transparent RGB.
constexpr std::uint8_t source[] = {
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x04,
    0x00, 0x00, 0x00, 0x04, 0x10, 0x06, 0x00, 0x00, 0x00, 0xf9, 0x61, 0x42, 0x3d, 0x00, 0x00, 0x00, 0x63, 0x49, 0x44, 0x41,
    0x54, 0x78, 0x9c, 0x15, 0xc9, 0x51, 0x0d, 0x80, 0x40, 0x10, 0x03, 0xd1, 0xae, 0x04, 0x4e, 0x02, 0x16, 0xb0, 0x80, 0x85,
    0x5a, 0xc0, 0x02, 0x16, 0xb0, 0x80, 0x85, 0x5a, 0xc0, 0x02, 0x16, 0x2e, 0x59, 0x05, 0x58, 0x28, 0xe9, 0xd7, 0xcb, 0x64,
    0x00, 0x00, 0xc3, 0x00, 0x09, 0x74, 0x2d, 0x8b, 0x14, 0xd7, 0xd5, 0x8e, 0xdb, 0x86, 0xac, 0xae, 0x7d, 0x27, 0xc9, 0x61,
    0x52, 0x4a, 0x1f, 0x87, 0x1d, 0xcf, 0x13, 0x80, 0xd4, 0x75, 0x5d, 0x59, 0x5d, 0xf7, 0x2d, 0x49, 0xc3, 0x92, 0x9d, 0x7e,
    0x1e, 0x00, 0x76, 0xd7, 0xfb, 0x92, 0x71, 0xce, 0xac, 0xae, 0xef, 0xb3, 0xed, 0x61, 0xfb, 0x07, 0x96, 0x90, 0x3e, 0xa1,
    0x98, 0x64, 0x77, 0x94, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82};

TEST(AssetsL1Texture, ImportStoreReopenAndDecode16Bit) {
    test::TestDirectory temp;
    const auto          path = temp.path() / "Samples.png";
    {
        std::ofstream file(path, std::ios::binary);
        file.write(reinterpret_cast<const char*>(source), sizeof(source));
        ASSERT_TRUE(file.good());
    }
    const auto descriptor = temp.path() / "L1.tproject";
    scene::create_native_project(descriptor, "L1");
    AssetDatabase database;
    const auto    id = import_texture_asset(database, path, read_texture_source(path, AssetKind::Texture2D));
    ASSERT_NE(database.find(id), nullptr);
    const auto                material = database.create("Mixed", MaterialAsset{}, "Materials");
    const AssetTextureBinding color{.texture = id,
                                    .texcoord = 1,
                                    .address_u = TextureAddress::Mirror,
                                    .address_v = TextureAddress::Clamp,
                                    .transform = {{.125F, .25F}, {2, .5F}, .375F},
                                    .sampling = {TextureFilter::Nearest, TextureFilter::Linear, TextureMipFilter::Nearest}};
    database.set_material_texture(material, "base_color_texture", color);
    database.set_material_texture(material, "normal_texture", AssetTextureBinding{id});
    {
        scene::NativeProject                  project(descriptor);
        const std::array<NativeAssetWrite, 2> writes{
            {{*database.find(id), std::nullopt, {}}, {*database.find(material), std::nullopt, {}}}};
        project.write(writes);
    }
    AssetDatabase        loaded;
    scene::NativeProject reopened(descriptor, &loaded);
    EXPECT_EQ(loaded.resolve_authored_material(material).textures.front(), color);
    const auto resolved = loaded.resolve_material(material);
    ASSERT_TRUE(resolved.normal_texture.image);
    ASSERT_TRUE(resolved.base_color_texture.image);
    EXPECT_EQ(resolved.normal_texture.texcoord, 0U);
    EXPECT_EQ(resolved.normal_texture.transform, TextureTransform{});
    EXPECT_EQ(resolved.base_color_texture.transform, color.transform);
    EXPECT_TRUE(std::ranges::equal(source, resolved.normal_texture.image->bytes()));
    EXPECT_TRUE(std::ranges::equal(source, resolved.base_color_texture.image->bytes()));
    const auto  record = reopened.asset_store().load(id);
    const auto* texture = record.get<Texture2DAsset>();
    ASSERT_NE(texture, nullptr);
    ASSERT_TRUE(texture->image);
    const auto bytes = texture->image->bytes();
    ASSERT_TRUE(std::ranges::equal(source, bytes));
    const auto precise = platform::decode_texture_unorm(bytes);
    const auto rgba8 = platform::decode_texture_image(bytes);
    ASSERT_EQ(precise.width, 4U);
    ASSERT_EQ(precise.height, 4U);
    ASSERT_EQ(rgba8.width, 4U);
    ASSERT_EQ(rgba8.height, 4U);
    for (unsigned i = 0; i < 16; ++i) {
        const unsigned   x = i % 4, y = i / 4;
        const std::array codes{x * 21845U, y * 21845U, x == y ? 0x12ffU : 0xe001U, i * 4369U};
        for (unsigned c = 0; c < 4; ++c) {
            EXPECT_NEAR(precise.pixels.at(i * 4 + c), codes[c] / 65535., 3e-8) << i << "/" << c;
            EXPECT_EQ(rgba8.pixels.at(i * 4 + c), codes[c] >> 8) << i << "/" << c;
        }
    }
    const DerivedDataOptions cache{.directory = temp.path() / "cache"};
    for (auto transfer : {TextureColorSpace::Linear, TextureColorSpace::SRgb}) {
        const TextureProductSettings settings{.color_space = transfer};
        const auto                   cold = cached_texture_product(bytes, settings, cache);
        ASSERT_EQ(cold.mips.size(), 3U);
        ASSERT_EQ(cold.bytes.size(), 84U);
        EXPECT_TRUE(std::ranges::equal(rgba8.pixels, std::span(cold.bytes).first(64)));
        // Each 2x2 cell contains two copies of each column and row.
        const bool srgb = transfer == TextureColorSpace::SRgb;
        for (unsigned i = 0; i < 4; i++) {
            const auto code = [&](unsigned half) { return srgb ? (half ? 218 : 60) : (half ? 213 : 43); };
            EXPECT_EQ(cold.bytes.at(64 + i * 4), code(i % 2));
            EXPECT_EQ(cold.bytes.at(65 + i * 4), code(i / 2));
            EXPECT_EQ(cold.bytes.at(67 + i * 4), 43 + 34 * (i % 2) + 136 * (i / 2));
        }
        EXPECT_EQ(cold.bytes.at(80), srgb ? 164 : 128);
        EXPECT_EQ(cold.bytes.at(83), 128);
        EXPECT_EQ(cached_texture_product(bytes, settings, cache).bytes, cold.bytes);
        auto capped = settings;
        capped.max_dimension = 2;
        const auto small = cached_texture_product(bytes, capped, cache);
        ASSERT_EQ(small.mips.size(), 2U);
        EXPECT_TRUE(std::ranges::equal(small.bytes, std::span(cold.bytes).subspan(64)));
    }
}

TEST(AssetsL1Texture, ContentAndChannelChangesCannotReuseStalePayloads) {
    test::TestDirectory      temp;
    const DerivedDataOptions cache{.directory = temp.path()};
    core::RgbaImage          image{4, 4, {}};
    for (unsigned i = 0; i < 16; ++i)
        image.pixels.insert(image.pixels.end(), {32, 96, 224, 255});
    const auto original = platform::encode_texture_png(image);
    for (unsigned i = 0; i < 16; ++i)
        image.pixels[i * 4] = 192;
    const auto revised = platform::encode_texture_png(image);
    const auto read = [&](auto const& bytes, TextureCompression codec) {
        return cached_texture_product(bytes, {.compression = codec}, cache).bytes;
    };
    using enum TextureCompression;
    const auto rg = read(original, BC5);
    const auto gb = read(original, BC5MetallicRoughness);
    ASSERT_EQ(rg.size(), 48U);
    ASSERT_EQ(gb.size(), rg.size());
    ASSERT_NE(rg, gb);
    EXPECT_NE(read(revised, BC5), rg);
    EXPECT_EQ(read(revised, BC5MetallicRoughness), gb);
    EXPECT_EQ(read(original, BC5), rg);
    EXPECT_EQ(read(original, BC5MetallicRoughness), gb);
    EXPECT_EQ(read(revised, None).at(0), 192);
    EXPECT_EQ(read(original, None).at(0), 32);
}
} // namespace
