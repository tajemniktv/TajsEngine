#include "engine/assets/texture_product.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {

using namespace tajs::assets;
using tajs::platform::RgbaImage;

void expect(bool passed, const char *message) {
    if (!passed) throw std::runtime_error(message);
}

void rejects(auto &&operation, const char *message) {
    try {
        operation();
    } catch (const std::invalid_argument &) {
        return;
    }
    throw std::runtime_error(message);
}

void mip_color_space() {
    const RgbaImage image{3, 1, {0, 0, 0, 0, 0, 0, 0, 255, 255, 255, 255, 255}};
    const DerivedDataOptions uncached{.enabled = false};
    const auto linear = build_texture_product(image, {}, uncached);
    const auto srgb = build_texture_product(image, {.color_space = TextureColorSpace::SRgb}, uncached);
    const std::array<std::uint8_t, 4> linear_pixel{85, 85, 85, 170};
    const std::array<std::uint8_t, 4> srgb_pixel{156, 156, 156, 170};
    expect(linear.mips.size() == 2 && linear.mips[0].row_bytes == 12 && linear.mips[1].row_bytes == 4 &&
           linear.mips[1].width == 1 && linear.mips[1].height == 1 && linear.mips[1].offset == 12,
           "Odd-size mip dimensions and byte offsets were not preserved.");
    expect(std::ranges::equal(std::span(linear.bytes).subspan(12), linear_pixel) &&
           std::ranges::equal(std::span(srgb.bytes).subspan(12), srgb_pixel),
           "Mip generation lost odd-size edge coverage, linear alpha, or sRGB color handling.");
    expect(std::ranges::equal(std::span(linear.bytes).first(12), image.pixels) &&
           std::ranges::equal(std::span(srgb.bytes).first(12), image.pixels), "Mip zero changed during product generation.");
}

void compressed_layout(const RgbaImage &image) {
    const DerivedDataOptions uncached{.enabled = false};
    for (const auto format : {TextureCompression::BC1, TextureCompression::BC3, TextureCompression::BC5, TextureCompression::BC7}) {
        const auto product = build_texture_product(image, {.compression = format}, uncached);
        const auto block = format == TextureCompression::BC1 ? 8u : 16u;
        expect(product.mips.size() == 4 && product.bytes.size() == 5 * block,
               "Compressed product does not store a complete tight block chain.");
        expect(product.mips[0].row_bytes == 2 * block && product.mips[0].row_count == 1 &&
               product.mips[1].width == 4 && product.mips[1].height == 2 && product.mips[1].row_bytes == block &&
               product.mips[3].offset == 4 * block && product.mips[3].row_count == 1,
               "Compressed mip dimensions or partial-block strides are wrong.");
    }
    rejects([&] { build_texture_product({3, 1, std::vector<std::uint8_t>(12)}, {.compression = TextureCompression::BC1}, uncached); },
            "The product builder accepted an unsupported compressed base extent.");
    rejects([&] { build_texture_product(image, {TextureColorSpace::SRgb, TextureCompression::BC5}, uncached); },
            "The product builder accepted sRGB BC5.");
}

void product_cache(const RgbaImage &image, const std::filesystem::path &directory) {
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
    const auto bc = build_texture_product(image, compressed, cache);
    auto rotated_extent = image;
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

void disposable_products(const std::filesystem::path &directory) {
    const DerivedDataOptions cache{.directory = directory / L"budget", .budget_bytes = 128};
    clear_derived_data(cache);
    const std::array<std::uint8_t, 1> source{42};
    const DerivedDataKey first{.product = "test", .input = source};
    auto other_version = first;
    other_version.builder_version = 2;
    unsigned builds = 0;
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
    expect(derived_bytes(other_version, cache, build) == expected && builds == 3 &&
               derived_data_usage(cache) <= cache.budget_bytes, "Changing the builder revision must remain inside the disk budget.");
    expect(derived_bytes(first, cache, build) == expected && builds == 4,
           "The cache must regenerate the product evicted to satisfy the budget.");

    std::filesystem::path product;
    for (const auto &entry : std::filesystem::directory_iterator(cache.directory)) {
        if (entry.path().extension() == L".product") product = entry.path();
    }
    expect(!product.empty(), "The cache must publish the rebuilt product.");
    { std::ofstream corrupt(product, std::ios::binary | std::ios::trunc); corrupt << "corrupt"; }
    expect(derived_bytes(first, cache, build) == expected && builds == 5,
           "A corrupt entry must be rebuilt from its source without affecting the output.");
    expect(clear_derived_data(cache) > 0 && derived_data_usage(cache) == 0,
           "Manual clearing must remove the managed derived products.");
}

} // namespace

int wmain(int argc, wchar_t **argv) try {
    if (argc != 2) throw std::invalid_argument("Expected a temporary cache root.");
    RgbaImage image{8, 4, std::vector<std::uint8_t>(8 * 4 * 4)};
    for (std::size_t index = 0; index < image.pixels.size(); ++index) image.pixels[index] = static_cast<std::uint8_t>(5 * index);
    mip_color_space();
    compressed_layout(image);
    product_cache(image, argv[1]);
    disposable_products(argv[1]);
    return 0;
} catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
}
