#include "tests/support/environment.h"
#include "engine/assets/texture_product.h"
#include "engine/platform/dds_image.h"
#include "engine/assets/asset_database.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>
#include <thread>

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

TEST(AssetsTextureProducts, SemanticGroupsAndCappedCache) {
    tajs::test::TestDirectory temp;
    DerivedDataOptions        cache{.directory = temp.path()};
    RgbaImage                 image{32, 16, std::vector<std::uint8_t>(32 * 16 * 4, 127)};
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
