#include "tests/support/environment.h"
#include "tests/support/block_palette.h"
#include "engine/assets/texture_product.h"
#include "engine/scene/authoring.h"
#include "engine/platform/dds_image.h"
#include "engine/assets/asset_database.h"
#include "engine/assets/native_asset_codec.h"
#include "engine/core/diagnostics/diagnostics.h"
#include "tajs_build_identity.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <barrier>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <future>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <thread>
#include <nlohmann/json.hpp>

namespace {

using namespace tajs::assets;
using tajs::platform::RgbaImage;

void expect(bool passed, const char* message) {
    if (!passed)
        throw std::runtime_error(message);
}

void rejects(auto&& operation, const char* message) {
    try {
        operation();
    } catch (const std::invalid_argument&) {
        return;
    }
    throw std::runtime_error(message);
}

void mip_color_space() {
    const RgbaImage                   image{3, 1, {0, 0, 0, 0, 0, 0, 0, 255, 255, 255, 255, 255}};
    const DerivedDataOptions          uncached{.enabled = false};
    const auto                        linear = build_texture_product(image, {}, uncached);
    const auto                        srgb = build_texture_product(image, {.color_space = TextureColorSpace::SRgb}, uncached);
    const std::array<std::uint8_t, 4> linear_pixel{85, 85, 85, 170};
    const std::array<std::uint8_t, 4> srgb_pixel{156, 156, 156, 170};
    expect(linear.mips.size() == 2 && linear.mips[0].row_bytes == 12 && linear.mips[1].row_bytes == 4 && linear.mips[1].width == 1 &&
               linear.mips[1].height == 1 && linear.mips[1].offset == 12,
           "Odd-size mip dimensions and byte offsets were not preserved.");
    expect(std::ranges::equal(std::span(linear.bytes).subspan(12), linear_pixel) &&
               std::ranges::equal(std::span(srgb.bytes).subspan(12), srgb_pixel),
           "Mip generation lost odd-size edge coverage, linear alpha, or sRGB color handling.");
    expect(std::ranges::equal(std::span(linear.bytes).first(12), image.pixels) &&
               std::ranges::equal(std::span(srgb.bytes).first(12), image.pixels),
           "Mip zero changed during product generation.");
}

TEST(AssetsTextureProducts, ReflectedVPreservesSignedZAndOtherChannels) {
    RgbaImage image{2, 1, {128, 204, 230, 17, 128, 51, 25, 99}};
    reflect_normal_map_v(image, false);
    EXPECT_EQ(image.pixels, (std::vector<std::uint8_t>{128, 51, 230, 17, 128, 204, 25, 99}));

    // Both XY inputs lie near (0, ±0.6). Only the XY-only encoding implies positive Z.
    reflect_normal_map_v(image, true);
    EXPECT_EQ(image.pixels, (std::vector<std::uint8_t>{128, 204, 229, 17, 128, 51, 229, 99}));
}

TEST(AssetsTextureProducts, BoxFilterSeparatesSrgbAndLinearAlpha) {
    RgbaImage const image{2, 2, {0, 0, 0, 0, 255, 255, 255, 255, 0, 0, 0, 0, 255, 255, 255, 255}};
    auto const      result = build_texture_product(image, {.color_space = TextureColorSpace::SRgb}, {.enabled = false});
    ASSERT_EQ(result.bytes.size(), 20U);
    EXPECT_NEAR(result.bytes[16], 188, 1);
    EXPECT_NEAR(result.bytes[19], 128, 1);
}
void float_mip_range() {
    tajs::core::LinearImage const image{3, 1, {-2, .25F, 0, .25F, 4, .5F, 0, .5F, 16, .75F, 0, .75F}};
    auto const                    product = build_hdr_texture_product(image, true);
    expect(product.float_pixels && product.settings.color_space == TextureColorSpace::Linear && product.mips.size() == 2 &&
               product.mips[0].row_bytes == 48 && product.mips[1].offset == 48 && product.bytes.size() == 64,
           "Float texture mip layout is incorrect.");
    expect(std::memcmp(product.bytes.data(), image.pixels.data(), 48) == 0, "Float texture source values were quantized or clipped.");
    std::array<float, 4> pixel{};
    std::memcpy(pixel.data(), product.bytes.data() + 48, sizeof(pixel));
    expect(pixel == std::array<float, 4>{6, .5F, 0, .5F}, "Float mips lost HDR range, signed samples, odd edge coverage, or alpha.");
    auto const capped = build_hdr_texture_product(image, false, 1);
    expect(capped.mips.size() == 1 && capped.bytes.size() == 16 && std::memcmp(capped.bytes.data(), pixel.data(), 16) == 0,
           "An HDR resolution cap must preserve signed area filtering without adding a mip chain.");
    expect(build_hdr_texture_product(image, false).bytes.size() == 48, "Disabled float mip generation still generated levels.");
}

void compressed_layout(const RgbaImage& image) {
    const DerivedDataOptions uncached{.enabled = false};
    for (const auto format : {TextureCompression::BC1, TextureCompression::BC3, TextureCompression::BC5, TextureCompression::BC7,
                              TextureCompression::BC4, TextureCompression::BC5MetallicRoughness}) {
        const auto product = build_texture_product(image, {.compression = format}, uncached);
        const auto block = (format == TextureCompression::BC1 || format == TextureCompression::BC4) ? 8u : 16u;
        expect(product.mips.size() == 4 && product.bytes.size() == 5 * block,
               "Compressed product does not store a complete tight block chain.");
        expect(product.mips[0].row_bytes == 2 * block && product.mips[0].row_count == 1 && product.mips[1].width == 4 &&
                   product.mips[1].height == 2 && product.mips[1].row_bytes == block && product.mips[3].offset == 4 * block &&
                   product.mips[3].row_count == 1,
               "Compressed mip dimensions or partial-block strides are wrong.");
    }
    RgbaImage source{4U, 4U, {}};
    for (unsigned i = 0; i < 16; ++i)
        source.pixels.insert(source.pixels.end(), {23, 94, 186, 255});
    auto plane = [&](unsigned channel) {
        auto red = source;
        for (unsigned i = 0; i < 16; ++i)
            red.pixels[i * 4] = source.pixels[i * 4 + channel];
        return build_texture_product(red, {.compression = TextureCompression::BC4, .generate_mips = false}, uncached).bytes;
    };
    auto const packed =
        build_texture_product(source, {.compression = TextureCompression::BC5MetallicRoughness, .generate_mips = false}, uncached);
    auto const g = plane(1), b = plane(2);
    expect(plane(0) != g && g != b && std::ranges::equal(g, std::span(packed.bytes).first(8)) &&
               std::ranges::equal(b, std::span(packed.bytes).last(8)),
           "BC5 metal/rough must store the original G,B channels.");
    for (auto format : {TextureCompression::BC4, TextureCompression::BC5MetallicRoughness})
        rejects([&] { build_texture_product(image, {TextureColorSpace::SRgb, format}, uncached); }, "Packed data cannot be sRGB.");
    rejects([&] { build_texture_product({3, 1, std::vector<std::uint8_t>(12)}, {.compression = TextureCompression::BC1}, uncached); },
            "The product builder accepted an unsupported compressed base extent.");
    rejects([&] { build_texture_product(image, {TextureColorSpace::SRgb, TextureCompression::BC5}, uncached); },
            "The product builder accepted sRGB BC5.");
}

void product_cache(const RgbaImage& image, const std::filesystem::path& directory) {
    const DerivedDataOptions cache{.directory = directory};
    const DerivedDataOptions uncached{.enabled = false};
    clear_derived_data(cache);
    expect(build_texture_product(image, {.generate_mips = false}, cache).bytes == image.pixels && derived_data_usage(cache) == 0,
           "Uncompressed mip zero was unnecessarily copied to derived storage.");
    const auto first = build_texture_product(image, {}, cache);
    const auto used = derived_data_usage(cache);
    expect(used != 0 && used < image.pixels.size(), "The uncompressed cache retained more than its generated mip tail.");
    expect(build_texture_product(image, {}, cache).bytes == first.bytes && derived_data_usage(cache) == used,
           "The same derived texture product was not reusable.");

    const TextureProductSettings compressed{.compression = TextureCompression::BC1};
    const auto                   bc = build_texture_product(image, compressed, cache);
    auto                         rotated_extent = image;
    std::swap(rotated_extent.width, rotated_extent.height);
    const auto reversed = build_texture_product(rotated_extent, compressed, cache);
    expect(reversed.bytes == build_texture_product(rotated_extent, compressed, uncached).bytes && bc.bytes != reversed.bytes,
           "Texture dimensions were omitted from product identity.");
    expect(build_texture_product(image, compressed, cache).bytes == bc.bytes && derived_data_usage(cache) > used,
           "Texture compression policy was omitted from product identity.");
    const auto packed_usage = derived_data_usage(cache);
    build_texture_product(image, {TextureColorSpace::SRgb, TextureCompression::BC1}, cache);
    const auto srgb_usage = derived_data_usage(cache);
    build_texture_product(image, {TextureColorSpace::SRgb, TextureCompression::BC1, false}, cache);
    expect(srgb_usage > packed_usage && derived_data_usage(cache) > srgb_usage,
           "The effective color space or mip policy was omitted from the derived cache.");
    clear_derived_data(cache);
}

void disposable_products(const std::filesystem::path& directory) {
    const DerivedDataOptions large{.directory = directory / L"packed"};
    clear_derived_data(large);
    const DerivedDataKey packed{.product = "packed", .input = {}, .settings = {}};
    unsigned             calls = 0;
    auto                 generate = [&] {
        ++calls;
        return std::vector<std::uint8_t>(131072, 43);
    };
    auto const original = derived_bytes(packed, large, generate);
    expect(derived_data_usage(large) < original.size() && derived_bytes(packed, large, generate) == original && calls == 1,
           "Large repetitive products should round-trip in compressed form.");
    clear_derived_data(large);
    const DerivedDataOptions cache{.directory = directory / L"budget", .budget_bytes = 128};
    clear_derived_data(cache);
    const std::array<std::uint8_t, 1> source{42};
    const DerivedDataKey              first{.product = "test", .input = source};
    auto                              other_version = first;
    other_version.builder_version = 2;
    unsigned   builds = 0;
    const auto build = [&] {
        ++builds;
        return std::vector<std::uint8_t>(48, 19);
    };
    auto disabled = cache;
    disabled.enabled = false;
    expect(derived_bytes(first, disabled, build).size() == 48 && derived_data_usage(cache) == 0,
           "Disabling the cache must still build a product without writing it.");
    const auto expected = derived_bytes(first, cache, build);
    expect(derived_bytes(first, cache, build) == expected && builds == 2, "Equal product keys must reuse the cached bytes.");
    expect(derived_bytes(other_version, cache, build) == expected && builds == 3 && derived_data_usage(cache) <= cache.budget_bytes,
           "Changing the builder revision must remain inside the disk budget.");
    expect(derived_bytes(first, cache, build) == expected && builds == 4,
           "The cache must regenerate the product evicted to satisfy the budget.");

    std::filesystem::path product;
    for (const auto& entry : std::filesystem::directory_iterator(cache.directory)) {
        if (entry.path().extension() == L".product")
            product = entry.path();
    }
    expect(!product.empty(), "The cache must publish the rebuilt product.");
    {
        std::ofstream corrupt(product, std::ios::binary | std::ios::trunc);
        corrupt << "corrupt";
    }
    expect(derived_bytes(first, cache, build) == expected && builds == 5,
           "A corrupt entry must be rebuilt from its source without affecting the output.");
    expect(clear_derived_data(cache) > 0 && derived_data_usage(cache) == 0, "Manual clearing must remove the managed derived products.");
}

void concurrent_products(const std::filesystem::path& directory) {
    const DerivedDataOptions cache{.directory = directory / L"concurrent"};
    clear_derived_data(cache);
    const std::array<std::uint8_t, 1>                                 input{13};
    const DerivedDataKey                                              key{.product = "concurrent-test", .input = input};
    const std::vector<std::uint8_t>                                   expected{1, 2, 3, 4};
    std::atomic<unsigned>                                             builds = 0;
    constexpr std::ptrdiff_t                                          request_count = 8;
    std::barrier                                                      start(request_count);
    std::array<std::future<std::vector<std::uint8_t>>, request_count> requests;
    for (auto& request : requests) {
        request = std::async(std::launch::async, [&] {
            start.arrive_and_wait();
            return derived_bytes(key, cache, [&] {
                ++builds;
                // Hold a cold build open so other requests reach the same miss.
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                return expected;
            });
        });
    }
    for (auto& request : requests)
        expect(request.get() == expected, "Concurrent requests received different product bytes.");
    expect(builds == 1, "Concurrent requests for one enabled cache product must share a single build.");
    expect(clear_derived_data(cache) > 0, "A shared build must still publish its cache entry.");

    rejects(
        [&] {
            derived_bytes(key, cache, []() -> std::vector<std::uint8_t> { throw std::invalid_argument("Test product could not build."); });
        },
        "A failing shared build must propagate the builder error.");
    expect(derived_data_usage(cache) == 0, "A failed shared build left a partial product.");
    expect(derived_bytes(key, cache, [&] { return expected; }) == expected,
           "A product request must be able to retry after a failed build.");
    clear_derived_data(cache);
}

} // namespace

TEST(AssetsTextureProducts, Contracts) {
    tajs::test::TestDirectory temp;
    RgbaImage                 image{8, 4, std::vector<std::uint8_t>(8 * 4 * 4)};
    for (std::size_t index = 0; index < image.pixels.size(); ++index)
        image.pixels[index] = static_cast<std::uint8_t>(5 * index);
    mip_color_space();
    float_mip_range();
    compressed_layout(image);
    product_cache(image, temp.path());
    disposable_products(temp.path());
    concurrent_products(temp.path());
}

TEST(AssetsTextureProducts, AutomaticNormalCompressionPreservesNegativeZ) {
    using enum TextureCompression;
    RgbaImage      image{32, 16, std::vector<std::uint8_t>(32 * 16 * 4, 128)};
    Texture2DAsset texture{};
    texture.max_dimension = 16;
    auto replace = [&](std::uint8_t blue) {
        image.pixels[image.pixels.size() - 2] = blue;
        texture.image = std::make_shared<ImageAsset const>(ImageAsset{tajs::platform::encode_texture_png(image)});
        apply_texture_import_policy(texture, TextureGroup::Normal);
    };
    replace(128);
    EXPECT_EQ(texture.compression, BC5);
    // A single negative sample rounds away at the capped level.
    replace(127);
    EXPECT_EQ(texture.compression, None);
    auto capped = texture;
    set_texture_compression(capped, "normal_error");
    ASSERT_TRUE(capped.normal_selection);
    EXPECT_TRUE(capped.normal_selection->negative_source);
    EXPECT_NE(capped.compression, BC5);
    texture.compression_override = true;
    texture.compression = BC5;
    replace(0);
    EXPECT_EQ(texture.compression, BC5);
    texture.compression_override = false;
    apply_texture_import_policy(texture, TextureGroup::Normal);
    EXPECT_EQ(texture.compression, None);
    replace(255);
    EXPECT_EQ(texture.compression, BC5);

    // Independent horizontal X and vertical Z steps cannot both share
    // a single interpolation axis. Keep the signed input recoverable
    // even if an explicit lossy product crosses the tangent plane.
    texture.max_dimension = 0;
    for (unsigned i = 0; i < image.width * image.height; ++i) {
        image.pixels[4 * i] = i % 2 ? 255 : 0;
        image.pixels[4 * i + 2] = i / image.width % 2 ? 128 : 127;
        image.pixels[4 * i + 3] = 255;
    }
    auto const encoded = tajs::platform::encode_texture_png(image);
    texture.image = std::make_shared<ImageAsset const>(ImageAsset{encoded});
    apply_texture_import_policy(texture, TextureGroup::Normal);
    ASSERT_EQ(texture.compression, None);
    tajs::test::TestDirectory temp;
    DerivedDataOptions        cache{.directory = temp.path()};
    auto const cook = [&] { return cached_texture_product(texture.image->bytes(), {.compression = texture.compression}, cache); };
    auto const reference = cook();
    ASSERT_TRUE(std::ranges::equal(image.pixels, std::span(reference.bytes).first(image.pixels.size())));
    set_texture_compression(texture, "bc7");
    apply_texture_import_policy(texture, TextureGroup::Normal);
    ASSERT_TRUE(texture.compression_override);
    ASSERT_EQ(texture.compression, BC7);
    auto const compressed = cook();
    unsigned   gained = 0, lost = 0;
    for (unsigned i = 0; i < image.width * image.height; ++i) {
        bool const source = image.pixels[4 * i + 2] >= 128;
        bool const sampled = tajs::test::mode6_channel(compressed, 0, i % image.width, i / image.width, 2) > .5;
        gained += sampled && !source;
        lost += !sampled && source;
    }
    std::cout << "BC7 signed chart positive Z gains=" << gained << " losses=" << lost << '\n';
    auto measured = texture;
    set_texture_compression(measured, "normal_error");
    ASSERT_TRUE(measured.normal_selection);
    EXPECT_GE(measured.normal_selection->bc7.sign_changes, gained + lost);
    EXPECT_EQ(measured.compression, None);
    EXPECT_EQ(compressed.bytes, cook().bytes);
    ASSERT_GT(clear_derived_data(cache), 0U);
    EXPECT_EQ(compressed.bytes, cook().bytes);
    set_texture_compression(texture, "automatic");
    ASSERT_EQ(texture.compression, None);
    EXPECT_EQ(reference.bytes, cook().bytes);
    EXPECT_TRUE(std::ranges::equal(texture.image->bytes(), encoded));
}

TEST(AssetsTextureProducts, MeasuredNormalSelection) {
    using enum TextureCompression;
    using namespace tajs;
    using enum scene::AssetOperation;
    NormalSelection rule{.bc5 = {4}, .bc7 = {5}, .xyz_bytes = 1024, .block_bytes = 256};
    EXPECT_EQ(rule.choose(), BC5);
    rule.bc5.sign_changes = 1;
    EXPECT_EQ(rule.choose(), BC7);
    rule.limit_degrees = 4.99;
    EXPECT_EQ(rule.choose(), None);
    rule.bc5.sign_changes = 0;
    rule.negative_source = true;
    EXPECT_EQ(rule.choose(), None);

    RgbaImage image{16, 16, {}};
    for (unsigned i = 0; i < 256; ++i) {
        image.pixels.insert(image.pixels.end(), {204, 128, 25, 255});
    }
    auto const     encoded = platform::encode_texture_png(image);
    Texture2DAsset texture{.image = std::make_shared<ImageAsset const>(ImageAsset{encoded}), .group = TextureGroup::Normal};
    set_texture_compression(texture, "normal_error");
    ASSERT_TRUE(texture.normal_selection);
    EXPECT_FALSE(texture.compression_override);
    EXPECT_EQ(texture.compression, BC7);
    auto const selected = *texture.normal_selection;
    EXPECT_TRUE(selected.negative_source);
    EXPECT_EQ(selected.limit_degrees, 5);
    EXPECT_EQ(selected.xyz_bytes, 1364U);
    EXPECT_EQ(selected.block_bytes, 368U);
    // Opaque mode 6 rounds 204 and 128 up by one. Z is already odd.
    double const expected =
        std::acos((153. * 155 + 3 + 205. * 205) / (std::hypot(153., 1., 205.) * std::hypot(155., 3., 205.))) * 180 / std::numbers::pi;
    EXPECT_NEAR(selected.bc7.worst_degrees, expected, .0001);
    EXPECT_THROW(set_normal_error_limit(texture, -1), std::invalid_argument);
    EXPECT_EQ(texture.normal_selection, selected);
    AssetDatabase database;
    auto          id = database.create("Measured normal", texture);
    auto          get = [&]() { return *database.find(id)->get<Texture2DAsset>(); };
    ASSERT_TRUE(scene::apply_asset_edit(
                    database, {.operation = SetTextureCompression, .asset = id, .property = "texture.normal_limit", .value = "0.1"})
                    .changed);
    EXPECT_EQ(get().compression, None);
    ASSERT_TRUE(scene::apply_asset_edit(database, {.operation = SetTextureMipmaps, .asset = id, .value = "false"}).changed);
    EXPECT_EQ(get().normal_selection->xyz_bytes, 1024U);
    EXPECT_EQ(get().normal_selection->block_bytes, 256U);
    test::TestDirectory dir;
    auto                saved = encode_native_asset(*database.find(id), dir.path());
    auto const          restored = decode_native_asset(saved, dir.path());
    ASSERT_EQ(restored.id, id);
    auto const& reopened = *restored.get<Texture2DAsset>();
    EXPECT_EQ(reopened.normal_selection, get().normal_selection);
    EXPECT_EQ(reopened.compression, None);
    EXPECT_TRUE(std::ranges::equal(reopened.image->bytes(), encoded));
    auto damaged = nlohmann::json::parse(saved);
    damaged["payload"]["normal_selection"]["limit_degrees"] = 190;
    EXPECT_THROW(decode_native_asset(damaged.dump(), dir.path()), std::exception);
    set_texture_compression(texture, "bc5");
    EXPECT_FALSE(texture.normal_selection);
    EXPECT_TRUE(texture.compression_override);
    set_texture_compression(texture, "automatic");
    EXPECT_FALSE(texture.compression_override);
    EXPECT_EQ(texture.compression, None);
    texture.group = TextureGroup::Preserve;
    EXPECT_THROW(set_texture_compression(texture, "normal_error"), std::invalid_argument);

    // Every center keeps its sign. Across the vertical split the displaced
    // sample at x=1 mixes 126 and 129 with weight (1/4 + 3/8)/2.
    // BC7 rounds 126 to 127. That moves 126.9375 to 127.625.
    RgbaImage split{4, 4, {}};
    for (unsigned i = 0; i < 16; ++i) {
        split.pixels.insert(split.pixels.end(), {255, 127, static_cast<std::uint8_t>(i % 4 < 2 ? 126 : 129), 255});
    }
    Texture2DAsset boundary{.image = std::make_shared<ImageAsset const>(ImageAsset{platform::encode_texture_png(split)}),
                            .generate_mips = false,
                            .group = TextureGroup::Normal};
    set_texture_compression(boundary, "normal_error");
    EXPECT_EQ(boundary.compression, BC7);
    boundary.generate_mips = true;
    apply_texture_import_policy(boundary, TextureGroup::Normal);
    ASSERT_TRUE(boundary.normal_selection);
    EXPECT_LT(boundary.normal_selection->bc7.worst_degrees, 1.);
    // Four crossings between 4 and 2, two more between 2 and 1.
    EXPECT_EQ(boundary.normal_selection->bc7.sign_changes, 6U);
    EXPECT_EQ(boundary.compression, None);
}

TEST(AssetsTextureProducts, SemanticGroupsAndCappedCache) {
    tajs::test::TestDirectory temp;
    DerivedDataOptions        cache{.directory = temp.path()};
    RgbaImage                 image{32, 16, std::vector<std::uint8_t>(32 * 16 * 4, 128)};
    auto                      encoded = tajs::platform::encode_texture_png(image);
    Texture2DAsset            texture{.image = std::make_shared<ImageAsset const>(ImageAsset{encoded})};
    SurfaceMaterial           material{};
    auto         slot = [](MaterialProperty p) { return static_cast<size_t>(p) - static_cast<size_t>(MaterialProperty::BaseColorTexture); };
    TextureGroup group{};
    include_texture_usage(group, material, slot(MaterialProperty::NormalTexture));
    apply_texture_import_policy(texture, group);
    EXPECT_EQ(texture.compression, TextureCompression::BC5);
    include_texture_usage(group, material, slot(MaterialProperty::BaseColorTexture));
    apply_texture_import_policy(texture, group);
    EXPECT_EQ(texture.compression, TextureCompression::None);
    group = {};
    material.alpha_cutoff = .5F;
    include_texture_usage(group, material, slot(MaterialProperty::BaseColorTexture));
    EXPECT_EQ(group, TextureGroup::AlphaColor);
    apply_texture_import_policy(texture, group);
    EXPECT_EQ(texture.compression, TextureCompression::BC3);
    group = {};
    include_texture_usage(group, material, slot(MaterialProperty::OcclusionTexture));
    apply_texture_import_policy(texture, group);
    EXPECT_EQ(texture.compression, TextureCompression::BC4);
    include_texture_usage(group, material, slot(MaterialProperty::MetallicRoughnessTexture));
    apply_texture_import_policy(texture, group);
    EXPECT_EQ(group, TextureGroup::Mixed);
    EXPECT_EQ(texture.compression, TextureCompression::BC7);
    include_texture_usage(group, material, slot(MaterialProperty::NormalTexture));
    EXPECT_EQ(group, TextureGroup::Preserve);
    apply_texture_import_policy(texture, TextureGroup::Masks);
    EXPECT_EQ(texture.compression, TextureCompression::BC7);
    TextureProductSettings settings{.compression = texture.compression, .max_dimension = 16};
    auto const             first = cached_texture_product(encoded, settings, cache);
    ASSERT_EQ(first.mips.size(), 5U);
    EXPECT_EQ(first.mips.front().width, 16U);
    EXPECT_EQ(first.mips.front().height, 8U);
    EXPECT_EQ(first.bytes.size(), (8U + 2U + 1U + 1U + 1U) * 16U);
    EXPECT_GT(derived_data_usage(cache), 0U);
    EXPECT_EQ(cached_texture_product(encoded, settings, cache).bytes, first.bytes);
    settings.max_dimension = 0;
    EXPECT_EQ(cached_texture_product(encoded, settings, cache).mips.front().width, 32U);
}

TEST(AssetsTextureProducts, CutoutBlockAlphaClassification) {
    RgbaImage image{16, 16, std::vector<std::uint8_t>(16 * 16 * 4)};
    for (unsigned i = 0; i < 256; ++i) {
        image.pixels[i * 4] = static_cast<std::uint8_t>(i);
        image.pixels[i * 4 + 1] = static_cast<std::uint8_t>(i * 19);
        image.pixels[i * 4 + 2] = static_cast<std::uint8_t>(i * 7);
        image.pixels[i * 4 + 3] = ((i + i / 16) % 2) ? 255 : 0;
    }
    auto const product = build_texture_product(
        image, {.color_space = TextureColorSpace::SRgb, .compression = TextureCompression::BC3, .generate_mips = false},
        DerivedDataOptions{.enabled = false});
    std::vector<std::uint8_t> dds(128);
    auto                      put = [&](unsigned offset, std::uint32_t value) { std::memcpy(dds.data() + offset, &value, sizeof(value)); };
    std::memcpy(dds.data(), "DDS ", 4);
    put(4, 124);
    put(8, 0x1007);
    put(12, 16);
    put(16, 16);
    put(76, 32);
    put(80, 4);
    std::memcpy(dds.data() + 84, "DXT5", 4);
    put(108, 0x1000);
    dds.insert(dds.end(), product.bytes.begin(), product.bytes.end());
    auto const decoded = tajs::platform::decode_dds_image(dds);
    ASSERT_EQ(decoded.pixels.size(), image.pixels.size());
    for (unsigned i = 3; i < image.pixels.size(); i += 4)
        EXPECT_EQ(image.pixels[i] >= 128, decoded.pixels[i] >= 128);
}

namespace {
using Json = nlohmann::json;

// Orthogonal sawtooth and threshold signals isolate the channels and exercise
// block variation and a metallic edge outside the 4-texel block boundaries.
unsigned roughness_code(unsigned x) { return 24U + 3U * (x % 64U); }
unsigned metallic_code(unsigned y) { return y % 64U < 27U ? 17U : 233U; }

std::shared_ptr<ImageAsset const> benchmark_texture(unsigned side, bool metallic) {
    RgbaImage image{side, side, std::vector<std::uint8_t>(std::size_t(side) * side * 4U, 255U)};
    for (unsigned y = 0; y < side; ++y) {
        auto* const row = image.pixels.data() + std::size_t(y) * side * 4U;
        for (unsigned x = 0; x < side; ++x) {
            row[4U * x + (metallic ? 3U : 0U)] = static_cast<std::uint8_t>(metallic ? metallic_code(y) : 255U - roughness_code(x));
        }
    }
    return std::make_shared<ImageAsset const>(ImageAsset::imported(tajs::platform::encode_texture_png(image)));
}

struct ErrorStats {
    double absolute = 0, squared = 0, maximum = 0;
    void add(double error) {
        absolute += std::abs(error);
        squared += error * error;
        maximum = std::max(maximum, std::abs(error));
    }
    Json summarize(std::size_t samples) const {
        return {{"mae", absolute / (255. * samples)}, {"rmse", std::sqrt(squared / samples) / 255.}, {"max_abs", maximum / 255.}};
    }
};

// Independent UNORM block decode in code-value units. Both modes use
// little-endian 3-bit selectors, with the six-entry mode appending 0 and 255.
struct Bc4Decode {
    std::array<double, 8> values;
    std::uint64_t         selectors = 0;
    explicit Bc4Decode(std::uint8_t const* block) : values{double(block[0]), double(block[1])} {
        for (unsigned i = 0; i < 6; ++i)
            selectors |= std::uint64_t(block[i + 2]) << (8U * i);
        unsigned const intervals = block[0] > block[1] ? 7U : 5U;
        for (unsigned i = 1; i < intervals; ++i)
            values[i + 1U] = ((intervals - i) * values[0] + i * values[1]) / intervals;
        if (intervals == 5U) {
            values[6] = 0;
            values[7] = 255;
        }
    }
    double operator[](unsigned pixel) const { return values[(selectors >> (3U * pixel)) & 7U]; }
};

Json benchmark_mip_errors(TextureProduct const& product, unsigned side, bool compressed) {
    auto axis_prefix = [side](auto code) {
        std::vector<unsigned> sums(side + 1U);
        for (unsigned i = 0; i < side; ++i)
            sums[i + 1U] = sums[i] + code(i);
        return sums;
    };
    auto const roughness = axis_prefix(roughness_code), metallic = axis_prefix(metallic_code);
    Json       report = Json::array();
    unsigned   level = 0;
    for (auto const& mip : product.mips) {
        unsigned const stride = 1U << level;
        expect(mip.width == side / stride && mip.height == mip.width, "Unexpected texture benchmark mip extent.");
        auto const mean = [stride](auto const& prefix, unsigned coordinate) {
            auto const start = coordinate * stride;
            return (prefix[start + stride] - prefix[start]) / double(stride);
        };
        auto const* base = product.bytes.data() + mip.offset;
        ErrorStats  rough_error, metal_error;
        auto const  check = [&](unsigned x, unsigned y, double g, double b) {
            rough_error.add(g - mean(roughness, x));
            metal_error.add(b - mean(metallic, y));
        };
        if (compressed) {
            for (unsigned by = 0; by < mip.row_count; ++by) {
                for (unsigned bx = 0; bx < (mip.width + 3U) / 4U; ++bx) {
                    auto const*     block = base + std::size_t(by) * mip.row_bytes + 16U * bx;
                    Bc4Decode const g(block), b(block + 8U);
                    for (unsigned y = 0; y < 4U && by * 4U + y < mip.height; ++y)
                        for (unsigned x = 0; x < 4U && bx * 4U + x < mip.width; ++x)
                            check(bx * 4U + x, by * 4U + y, g[y * 4U + x], b[y * 4U + x]);
                }
            }
        } else {
            for (unsigned y = 0; y < mip.height; ++y) {
                auto const* row = base + std::size_t(y) * mip.row_bytes;
                for (unsigned x = 0; x < mip.width; ++x)
                    check(x, y, row[4U * x + 1U], row[4U * x + 2U]);
            }
            if (level == 0)
                expect(rough_error.maximum == 0. && metal_error.maximum == 0., "Mip-zero source-expression packing changed.");
        }
        auto const samples = std::size_t(mip.width) * mip.height;
        report.push_back({{"level", level++},
                          {"extent", mip.width},
                          {"samples", samples},
                          {"roughness", rough_error.summarize(samples)},
                          {"metallic", metal_error.summarize(samples)}});
    }
    return report;
}

auto time_ddc_product(auto const& build, bool cold) {
    using namespace tajs::diagnostics;
    auto const   cut = recorder().publication_cut();
    auto const   start = std::chrono::steady_clock::now();
    auto         product = build();
    double const elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    auto const   snapshot = recorder().snapshot(cut.event_sequence, cut.frame_sequence);
    double       generated = 0, hits = 0;
    for (auto const& event : snapshot.events) {
        if (event.kind != EventKind::Counter || event.status != Status::Valid)
            continue;
        auto const label = std::string_view(event.label.data());
        if (label == "DDC.GeneratedBytes")
            generated += event.value;
        else if (label == "DDC.HitBytes")
            hits += event.value;
    }
    expect(cold ? generated > 0 && hits == 0 : generated == 0 && hits > 0, "Texture benchmark did not observe the selected DDC state.");
    return std::pair(std::move(product), Json{{"wall_ms", elapsed}, {"generated_bytes", generated}, {"hit_bytes", hits}});
}
} // namespace

TEST(AssetsTextureProducts, DISABLED_MetallicRoughnessBenchmark) {
    auto const& runtime = tajs::test::runtime_options();
    ASSERT_TRUE(runtime.isolated && testing::UnitTest::GetInstance()->test_to_run_count() == 1 && !runtime.artifacts.empty())
        << "Run this benchmark alone with --test-in-process and --test-artifacts.";
    auto const     config_path = runtime.artifacts / "texture-product-benchmark.json";
    auto const     config = std::filesystem::exists(config_path) ? Json::parse(std::ifstream(config_path)) : Json::object();
    auto const     sizes = config.value("sizes", std::vector<unsigned>{512});
    unsigned const repeats = config.value("repeats", 1U);
    ASSERT_TRUE(!sizes.empty() && sizes.size() <= 5 && repeats >= 1 && repeats <= 10);
    ASSERT_TRUE(std::ranges::all_of(sizes, [](auto size) { return size >= 512 && size <= 8192 && std::has_single_bit(size); }));
    tajs::test::TestDirectory output;
    tajs::diagnostics::recorder().configure(
        {.enabled = true, .cpu_scopes = false, .sparse_events = true, .tracy_cpu = false, .measure_observer_cost = false});
    Json report = {{"schema", 1},
                   {"sizes", sizes},
                   {"repeats", repeats},
                   {"samples", Json::array()},
                   {"scope", "CPU wall time of expression packing and complete staged mip products; no GPU or import timing"},
                   {"fixture", "1-R roughness sawtooth and A metallic threshold stripe; analytical box means in linear UNORM"}};
#ifdef TAJS_SOURCE_REVISION
    report["build"] = {{"commit", TAJS_SOURCE_REVISION}, {"dirty", std::string_view(TAJS_SOURCE_DIRTY) == "true"}};
#endif
    for (unsigned side : sizes) {
        auto const gloss = benchmark_texture(side, false);
        auto const metal = benchmark_texture(side, true);
        for (unsigned repeat = 0; repeat < repeats; ++repeat) {
            SCOPED_TRACE(side);
            SCOPED_TRACE(repeat);
            DerivedDataOptions const cache{.directory = output.path() / "ddc"};
            expect(derived_data_usage(cache) == 0, "Texture benchmark cache must start empty.");
            set_derived_data_options(cache);
            auto const pack = [&] {
                return metallic_roughness_image(gloss, metal, {RoughnessChannel::Red, RoughnessChannel::Alpha, true});
            };
            auto [cold_image, pack_cold] = time_ddc_product(pack, true);
            auto const packed_hash = hash_asset_bytes(cold_image->bytes());
            cold_image.reset(); // Release the weak-product cache's only strong reference before the DDC lookup.
            auto [packed, pack_warm] = time_ddc_product(pack, false);
            EXPECT_EQ(hash_asset_bytes(packed->bytes()), packed_hash);
            Json trial = {{"extent", side},
                          {"repeat", repeat + 1U},
                          {"packing",
                           {{"cold", pack_cold},
                            {"warm", pack_warm},
                            {"encoded_bytes", packed->bytes().size()},
                            {"sha256", packed_hash},
                            {"cache_bytes", derived_data_usage(cache)}}},
                          {"mips", Json::object()}};
            for (bool compressed : {false, true}) {
                auto const codec = compressed ? TextureCompression::BC5MetallicRoughness : TextureCompression::None;
                auto const build = [&] { return cached_texture_product(packed->bytes(), {.compression = codec}, cache); };
                auto const cache_before = derived_data_usage(cache);
                auto [product, cold] = time_ddc_product(build, true);
                auto const hash = hash_asset_bytes(product.bytes);
                auto const bytes = product.bytes.size();
                auto const errors = benchmark_mip_errors(product, side, compressed);
                product = {};
                auto [cached, warm] = time_ddc_product(build, false);
                EXPECT_EQ(hash_asset_bytes(cached.bytes), hash);
                trial["mips"][compressed ? "bc5_metallic_roughness" : "rgba8"] = {{"cold", cold},
                                                                                  {"warm", warm},
                                                                                  {"payload_bytes", bytes},
                                                                                  {"sha256", hash},
                                                                                  {"cache_bytes", derived_data_usage(cache) - cache_before},
                                                                                  {"levels", errors}};
            }
            report["samples"].push_back(std::move(trial));
            auto file = std::ofstream(output.path() / "texture-products.json");
            file.exceptions(std::ios::failbit | std::ios::badbit);
            file << report.dump(2) << '\n';
            file.close();
            expect(clear_derived_data(cache) > 0, "Cannot clear the isolated texture benchmark cache after a trial.");
        }
    }
}
