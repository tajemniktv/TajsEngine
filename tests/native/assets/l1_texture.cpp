#include "engine/assets/native_import.h"
#include "engine/assets/native_asset_codec.h"
#include "engine/assets/texture_product.h"
#include "engine/project/native_project.h"
#include "tests/support/environment.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>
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

TEST(AssetsL1Texture, MetallicRoughnessRecipeUsesLinearEightBitChannels) {
    auto const input = std::make_shared<ImageAsset const>(ImageAsset::imported(source));
    auto const packed = metallic_roughness_image(input, {}, {RoughnessChannel::Blue, RoughnessChannel::Alpha, true});
    ASSERT_TRUE(packed);
    auto const pixels = platform::decode_texture_image(packed->bytes());
    ASSERT_EQ(pixels.width, 4U);
    ASSERT_EQ(pixels.height, 4U);
    ASSERT_TRUE(std::ranges::equal(source, input->bytes()));
    auto const precise = platform::decode_texture_unorm(input->bytes());
    for (unsigned i = 0; i < 16; ++i) {
        auto const blue16 = i % 4 == i / 4 ? 0x12ffU : 0xe001U;
        auto const alpha16 = i * 4369U;
        EXPECT_EQ(pixels.pixels.at(i * 4 + 1U), 255U - (blue16 >> 8));
        EXPECT_EQ(pixels.pixels.at(i * 4 + 2U), alpha16 >> 8);
        EXPECT_NEAR(precise.pixels.at(i * 4 + 2U), blue16 / 65535., 3e-8);
    }
    // The full-precision input and the cooked signal differ measurably.
    EXPECT_GT(std::abs((1.F - precise.pixels.at(2U)) - pixels.pixels.at(1U) / 255.F), 0.003F);
}

TEST(AssetsL1Texture, RecipeCompressionIsLocalToMaterialUse) {
    using enum TextureCompression;
    AssetDatabase database;
    auto const    image = std::make_shared<ImageAsset const>(ImageAsset::imported(source));
    auto const    id = database.create("Source", Texture2DAsset{.image = image, .compression = BC5});
    auto const    material = database.create("Shared source", MaterialAsset{});
    database.set_material_texture(material, "normal_texture", AssetTextureBinding{id});
    AssetTextureBinding binding{
        .texture = id, .metallic_roughness = MetallicRoughnessExpression{.channels = {RoughnessChannel::Red, RoughnessChannel::Green}}};
    constexpr auto slot = "metallic_roughness_texture";
    database.set_material_texture(material, slot, binding);
    auto const initial = database.resolve_material(material);
    EXPECT_EQ(initial.metallic_roughness_texture.compression, None);
    for (auto codec : {BC5MetallicRoughness, BC7, None}) {
        binding.metallic_roughness->compression = codec;
        database.set_material_texture(material, slot, binding);
        auto const encoded = encode_native_asset(*database.find(material), {});
        auto const restored = decode_native_asset(encoded, {});
        database.replace(material, *restored.get<MaterialAsset>());
        auto const resolved = database.resolve_material(material);
        EXPECT_EQ(resolved.metallic_roughness_texture.image, initial.metallic_roughness_texture.image);
        EXPECT_EQ(resolved.metallic_roughness_texture.compression, codec);
        EXPECT_EQ(resolved.normal_texture.image, image);
        EXPECT_EQ(resolved.normal_texture.compression, BC5);
    }
    binding.metallic_roughness->compression = BC4;
    EXPECT_THROW(database.set_material_texture(material, slot, binding), std::invalid_argument);
    EXPECT_EQ(database.resolve_material(material).metallic_roughness_texture.compression, None);
}

TEST(AssetsL1Texture, AutoPreservesDistinctScalarFormatsUntilExplicitProductOverride) {
    using enum TextureCompression;
    AssetDatabase       database;
    auto const          image = std::make_shared<ImageAsset const>(ImageAsset::imported(source));
    auto const          rough = database.create("Roughness", Texture2DAsset{.image = image, .compression = None});
    auto const          metal = database.create("Metallic", Texture2DAsset{.image = image, .compression = BC7});
    auto const          material = database.create("Finish", MaterialAsset{});
    AssetTextureBinding binding{.texture = rough,
                                .metallic_roughness = MetallicRoughnessExpression{.channels = {}, .metallic_texture = metal}};
    constexpr auto      slot = "metallic_roughness_texture";
    database.set_material_texture(material, slot, binding);
    auto const split = database.resolve_material(material);
    EXPECT_EQ(split.metallic_roughness_texture.compression, None);
    ASSERT_TRUE(split.metallic_texture.image);
    EXPECT_EQ(split.metallic_texture.compression, BC7);
    binding.metallic_roughness->compression = BC5MetallicRoughness;
    database.set_material_texture(material, slot, binding);
    auto const packed = database.resolve_material(material);
    EXPECT_FALSE(packed.metallic_texture.image);
    EXPECT_EQ(packed.metallic_roughness_texture.compression, BC5MetallicRoughness);
    EXPECT_EQ(database.find(rough)->texture_compression(), None);
    EXPECT_EQ(database.find(metal)->texture_compression(), BC7);
}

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

// Decode a BC5_UNORM component as an ideal rational BC4 palette. Hardware
// interpolation rounding belongs to the offscreen sampling checks.
double bc5_signed_component(TextureProduct const& product, unsigned mip, unsigned x, unsigned y, unsigned channel) {
    auto const&   layout = product.mips.at(mip);
    auto const    base = layout.offset + (y / 4) * layout.row_bytes + (x / 4) * 16 + channel * 8;
    double const  a = product.bytes.at(base), b = product.bytes.at(base + 1);
    std::uint64_t selectors = 0;
    for (unsigned i = 0; i < 6; ++i)
        selectors |= std::uint64_t(product.bytes.at(base + 2 + i)) << (8 * i);
    auto const   index = (selectors >> (3 * ((y % 4) * 4 + x % 4))) & 7U;
    double const steps = a > b ? 7 : 5;
    double const weight = (double(index) - 1) / steps;
    double const code = index == 0 ? a : index == 1 ? b : (a <= b && index >= 6) ? (index == 6 ? 0 : 255) : a * (1 - weight) + b * weight;
    return code / 127.5 - 1;
}

TEST(AssetsL1Texture, LinearCapAndBc5PreservePerLevelHalfCodes) {
    // R averages 64.5 and 80 in adjacent pairs, then 72.5 after
    // rounding, whereas one reduction from the source gives 72.25.
    // Blue exists only at zero alpha. Both must be filtered independently.
    core::RgbaImage image{8, 8, {}};
    for (unsigned i = 0; i < 16; ++i)
        image.pixels.insert(image.pixels.end(), {64, 192, 255, 0, 65, 193, 0, 255, 80, 208, 0, 0, 80, 208, 0, 0});
    DerivedDataOptions const cache{.enabled = false};
    for (unsigned cap : {0U, 4U}) {
        SCOPED_TRACE(cap);
        auto const     raw = build_texture_product(image, {.max_dimension = cap}, cache);
        auto const     blocks = build_texture_product(image, {.compression = TextureCompression::BC5, .max_dimension = cap}, cache);
        unsigned const first = cap ? 0U : 1U;
        ASSERT_EQ(raw.mips.size(), first + 3);
        ASSERT_EQ(blocks.mips.size(), raw.mips.size());
        for (unsigned level = first; level < first + 3; ++level) {
            SCOPED_TRACE(level);
            auto const& mip = raw.mips.at(level);
            for (unsigned x = 0; x < mip.width; ++x) {
                bool const       odd_column = level == first && x % 2 != 0;
                unsigned const   alpha = level == first ? (odd_column ? 0U : 128U) : 64U;
                unsigned const   red = level == first ? (odd_column ? 80U : 65U) : 73U;
                std::array const expected{red, red + 128U, alpha, alpha};
                for (unsigned c = 0; c < 4; ++c)
                    EXPECT_EQ(raw.bytes.at(mip.offset + 4 * x + c), expected[c]);
                // Only two codes per plane, both representable as BC5 endpoints.
                for (unsigned c = 0; c < 2; ++c)
                    EXPECT_NEAR((bc5_signed_component(blocks, level, x, 0, c) + 1) * 127.5, expected[c], 1.e-10);
            }
        }
    }
}

using Signal = std::array<double, 3>;
double signal_length(Signal n) { return std::hypot(n[0], n[1], n[2]); }
double angular_error(Signal a, Signal b) {
    double const dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    return std::acos(std::clamp(dot / (signal_length(a) * signal_length(b)), -1., 1.)) * 180 / std::numbers::pi;
}

TEST(AssetsL1Texture, NormalFilteringSeparatesReconstructionFromBlockEncoding) {
    test::TestDirectory      temp;
    const DerivedDataOptions cache{.directory = temp.path()};
    auto const               reconstruct = [](double x, double y) { return Signal{x, y, std::sqrt(std::max(0., 1 - x * x - y * y))}; };
    // Two representable endpoints per channel isolate filtering from codec
    // loss. A full period cancels Y while X and Z remain unchanged.
    for (double scale : {1., .5, -1.}) {
        for (unsigned stripe : {1U, 2U, 4U}) {
            SCOPED_TRACE(testing::Message() << "scale " << scale << " stripe " << stripe);
            double const    length = std::abs(scale);
            auto const      normal = [&](double sign) { return Signal{.4 * length, .6 * length * sign, std::sqrt(.48) * scale}; };
            core::RgbaImage image{8, 8, {}};
            for (unsigned i = 0; i < 64; ++i) {
                for (double value : normal((i % 8 / stripe) % 2 ? -1. : 1.))
                    image.pixels.push_back(static_cast<std::uint8_t>(std::lround((1 + value) * 127.5)));
                image.pixels.push_back(255);
            }
            auto const bytes = platform::encode_texture_png(image);
            auto const raw = cached_texture_product(bytes, {}, cache);
            auto const blocks = cached_texture_product(bytes, {.compression = TextureCompression::BC5}, cache);
            ASSERT_EQ(raw.mips.size(), 4U);
            ASSERT_EQ(blocks.mips.size(), 4U);
            for (unsigned level = 0; level < 4; ++level) {
                SCOPED_TRACE(level);
                unsigned const footprint = 1U << level;
                bool const     filtered = footprint > stripe;
                for (unsigned y = 0; y < 8 / footprint; ++y)
                    for (unsigned x = 0; x < 8 / footprint; ++x) {
                        auto const  expected = normal(filtered ? 0. : (x * footprint / stripe) % 2 ? -1. : 1.);
                        auto const& mip = raw.mips.at(level);
                        Signal      xyz{};
                        for (unsigned c = 0; c < 3; ++c) {
                            xyz[c] = raw.bytes.at(mip.offset + y * mip.row_bytes + 4 * x + c) / 127.5 - 1.;
                            EXPECT_NEAR(xyz[c], expected[c], 1. / 255 + 1e-12);
                        }
                        EXPECT_NEAR(signal_length(xyz), length * (filtered ? .8 : 1.), .007);
                        EXPECT_LT(angular_error(xyz, expected), 1.);
                        // RG8 control uses the identical uncompressed R,G bytes
                        // at this mip. No project format or sampler is changed.
                        auto const rg = reconstruct(xyz[0], xyz[1]);
                        auto const bc =
                            reconstruct(bc5_signed_component(blocks, level, x, y, 0), bc5_signed_component(blocks, level, x, y, 1));
                        EXPECT_LT(angular_error(bc, rg), .01);
                        double const loss = angular_error(rg, xyz);
                        if (scale < 0)
                            EXPECT_GT(loss, 80.);
                        else if (scale < 1)
                            EXPECT_GT(loss, 15.);
                        else if (filtered)
                            EXPECT_NEAR(loss, 6.38, .2);
                        else
                            EXPECT_LT(loss, .5);
                    }
            }
        }
    }
}
} // namespace
