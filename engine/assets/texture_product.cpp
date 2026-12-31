#include "engine/assets/texture_product.h"

#include "engine/assets/block_compression.h"
#include "engine/assets/native_asset_codec.h"
#include "engine/platform/hdr_image.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <mutex>
#include <numbers>
#include <stdexcept>
#include <unordered_map>

namespace tajs::assets {
namespace {
using platform::RgbaImage;

constexpr unsigned      rgba_components = 4U;
constexpr unsigned      maximum_texture_extent = 16'384U;
constexpr std::uint32_t product_version = 1U;
constexpr std::uint32_t builder_version(RgbaImage const& base, TextureProductSettings settings) {
    // Only the uncompressed power-of-two sRGB chain changed. The encoded
    // cache uses the extent after the dimension cap, like the decoded cook.
    return settings.color_space == TextureColorSpace::SRgb && settings.compression == TextureCompression::None && settings.generate_mips &&
                   std::max(base.width, base.height) > 1U && std::has_single_bit(base.width) && std::has_single_bit(base.height)
               ? 3U
               : 2U;
}

auto const srgb_to_linear = [] {
    std::array<double, 256U> table{};
    for (std::size_t i = 0U; i < table.size(); ++i) {
        double const value = static_cast<double>(i) / 255.0;
        table[i] = value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
    }
    return table;
}();

double encode_srgb(double const linear) {
    return 255.0 * (linear <= 0.0031308 ? linear * 12.92 : 1.055 * std::pow(linear, 1.0 / 2.4) - 0.055);
}

RgbaImage downsample(RgbaImage const& source, TextureColorSpace const color_space) {
    unsigned const width = std::max(1U, source.width / 2U);
    unsigned const height = std::max(1U, source.height / 2U);
    RgbaImage      destination{
        .width = width, .height = height, .pixels = std::vector<std::uint8_t>(static_cast<std::size_t>(width) * height * rgba_components)};
    bool const   srgb = color_space == TextureColorSpace::SRgb;
    double const area = static_cast<double>(source.width) * static_cast<double>(source.height);
    for (unsigned y = 0U; y < height; ++y) {
        unsigned const top = y * source.height;
        unsigned const bottom = top + source.height;
        for (unsigned x = 0U; x < width; ++x) {
            unsigned const                      left = x * source.width;
            unsigned const                      right = left + source.width;
            std::array<double, rgba_components> sum{};
            // Measure source coverage in scaled integer coordinates, including odd-size edge texels.
            for (unsigned sy = top / height; sy * height < bottom; ++sy) {
                unsigned const covered_y = std::min(bottom, (sy + 1U) * height) - std::max(top, sy * height);
                for (unsigned sx = left / width; sx * width < right; ++sx) {
                    unsigned const covered_x = std::min(right, (sx + 1U) * width) - std::max(left, sx * width);
                    unsigned const weight = covered_x * covered_y;
                    auto const     offset = (static_cast<std::size_t>(sy) * source.width + sx) * rgba_components;
                    for (unsigned component = 0U; component < rgba_components; ++component) {
                        unsigned const value = source.pixels[offset + component];
                        double const   linear = srgb && component < 3U ? srgb_to_linear[value] : static_cast<double>(value);
                        sum[component] += static_cast<double>(weight) * linear;
                    }
                }
            }
            auto const offset = (static_cast<std::size_t>(y) * width + x) * rgba_components;
            for (unsigned component = 0U; component < rgba_components; ++component) {
                double const average = sum[component] / area;
                double const encoded = srgb && component < 3U ? encode_srgb(average) : average;
                destination.pixels[offset + component] = static_cast<std::uint8_t>(std::clamp(std::lround(encoded), 0L, 255L));
            }
        }
    }
    return destination;
}

std::array<std::uint8_t, 11U> cache_settings(RgbaImage const& image, TextureProductSettings settings) {
    std::array<std::uint8_t, 11U> bytes{};
    for (std::size_t byte = 0U; byte < 4U; ++byte) {
        bytes[byte] = static_cast<std::uint8_t>(image.width >> (byte * 8U));
        bytes[byte + 4U] = static_cast<std::uint8_t>(image.height >> (byte * 8U));
    }
    bytes[8U] = static_cast<std::uint8_t>(settings.color_space);
    bytes[9U] = static_cast<std::uint8_t>(settings.compression);
    bytes[10U] = settings.generate_mips ? std::uint8_t{1U} : std::uint8_t{0U};
    return bytes;
}

struct MetallicRoughnessImage {
    std::weak_ptr<ImageAsset const> primary;
    std::weak_ptr<ImageAsset const> metallic;
    MetallicRoughnessChannels       channels;
    std::weak_ptr<ImageAsset const> derived;
    bool                            has_metallic;
};

std::uint8_t scalar_channel(std::uint8_t const* pixel, RoughnessChannel channel) {
    return channel == RoughnessChannel::One ? std::uint8_t{255U} : pixel[static_cast<std::size_t>(channel) - 1U];
}
} // namespace

std::shared_ptr<ImageAsset const> metallic_roughness_image(std::shared_ptr<ImageAsset const> const& primary,
                                                           std::shared_ptr<ImageAsset const> const& metallic,
                                                           MetallicRoughnessChannels                channels) {
    using enum RoughnessChannel;
    if (!primary || !valid_metallic_roughness_channels(channels) || (metallic && (channels.roughness == One || channels.metallic == One))) {
        throw std::invalid_argument("Invalid metallic and roughness texture inputs.");
    }
    // Distinct asset IDs can share source bytes. Reuse the primary decode
    // without changing either authored dependency.
    auto const                                                                separate_image = metallic && metallic != primary;
    static std::mutex                                                         mutex;
    static std::unordered_multimap<ImageAsset const*, MetallicRoughnessImage> images;
    auto const                                                                find = [&]() -> std::shared_ptr<ImageAsset const> {
        auto const [begin, end] = images.equal_range(primary.get());
        for (auto it = begin; it != end; ++it) {
            auto const& entry = it->second;
            if (entry.channels == channels && entry.has_metallic == static_cast<bool>(metallic) && entry.primary.lock() == primary &&
                entry.metallic.lock() == metallic) {
                if (auto image = entry.derived.lock())
                    return image;
            }
        }
        return {};
    };
    {
        std::scoped_lock lock(mutex);
        if (auto image = find())
            return image;
    }

    auto const source = primary->bytes();
    auto const second = separate_image ? metallic->bytes() : std::span<std::uint8_t const>{};
    if (platform::is_hdr_image(source) || (separate_image && platform::is_hdr_image(second)))
        throw std::invalid_argument("Metallic and roughness packing requires linear UNORM inputs.");
    auto const [width, height] = platform::texture_image_dimensions(source);
    if (!width || !height || width > maximum_texture_extent || height > maximum_texture_extent)
        throw std::invalid_argument("Invalid dimensions for metallic and roughness packing.");
    if (separate_image) {
        auto const [second_width, second_height] = platform::texture_image_dimensions(second);
        if (width != second_width || height != second_height)
            throw std::invalid_argument("Metallic and roughness inputs must have equal dimensions to pack.");
    }
    std::array const settings{static_cast<std::uint8_t>(channels.roughness), static_cast<std::uint8_t>(channels.metallic),
                              static_cast<std::uint8_t>(channels.invert_roughness)};
    auto const       secondary_hash = separate_image ? hash_asset_bytes(second) : std::string{};
    std::array<std::string_view, 1> const dependencies{secondary_hash};
    auto const                            encoded = derived_bytes(
        {.product = "linear-metallic-roughness-image", .input = source, .settings = settings, .dependency_versions = dependencies},
        derived_data_options(), [&] {
            auto       packed = decoded_texture(source);
            auto const metal = separate_image ? decoded_texture(second) : RgbaImage{};
            for (std::size_t i = 0U; i < packed.pixels.size(); i += rgba_components) {
                auto* const pixel = packed.pixels.data() + i;
                auto const  roughness = scalar_channel(pixel, channels.roughness);
                auto const  metalness = scalar_channel(separate_image ? metal.pixels.data() + i : pixel, channels.metallic);
                pixel[0U] = 255U;
                pixel[1U] = channels.invert_roughness ? static_cast<std::uint8_t>(255U - roughness) : roughness;
                pixel[2U] = metalness;
                pixel[3U] = 255U;
            }
            return platform::encode_texture_png(packed);
        });
    auto             image = std::make_shared<ImageAsset const>(ImageAsset::imported(encoded));
    std::scoped_lock lock(mutex);
    if (auto existing = find())
        return existing;
    // Drop unused items periodically. Live render worlds keep their products
    // available across publication, undo and view changes.
    static unsigned insertions = 0;
    if (++insertions % 64U == 0U)
        std::erase_if(images, [](auto const& entry) { return entry.second.derived.expired(); });
    images.emplace(primary.get(), MetallicRoughnessImage{primary, metallic, channels, image, static_cast<bool>(metallic)});
    return image;
}

void validate_texture_product_input(RgbaImage const& image, TextureProductSettings settings) {
    if (image.width == 0U || image.height == 0U || image.width > maximum_texture_extent || image.height > maximum_texture_extent) {
        throw std::invalid_argument("Invalid dimensions for a sampled texture.");
    }
    if (image.pixels.size() != static_cast<std::size_t>(image.width) * image.height * rgba_components) {
        throw std::invalid_argument("Texture dimensions do not match the number of RGBA8 bytes.");
    }
    if (settings.color_space != TextureColorSpace::Linear && settings.color_space != TextureColorSpace::SRgb) {
        throw std::invalid_argument("Texture products require an effective linear or sRGB color space.");
    }
    if (settings.compression < TextureCompression::None || settings.compression > TextureCompression::BC5MetallicRoughness) {
        throw std::invalid_argument("Unknown texture compression format.");
    }
    if (settings.compression != TextureCompression::None && (image.width % 4U != 0U || image.height % 4U != 0U)) {
        throw std::invalid_argument("Block compression requires texture width and height divisible by four.");
    }
    if (requires_linear_slot(settings.compression) && settings.color_space == TextureColorSpace::SRgb) {
        throw std::invalid_argument("BC4 and BC5 require linear data.");
    }
}

namespace {
std::size_t layout_texture(TextureProduct& output, platform::RgbaImage const& extent, TextureProductSettings settings) {
    TextureProduct result{.settings = settings, .mips = {}, .bytes = {}};
    auto const     levels = settings.generate_mips ? static_cast<unsigned>(std::bit_width(std::max(extent.width, extent.height))) : 1U;
    result.mips.reserve(levels);
    bool const  compressed = settings.compression != TextureCompression::None;
    auto const  block_bytes = static_cast<unsigned>(block_compression::block_bytes(settings.compression));
    auto        width = extent.width;
    auto        height = extent.height;
    std::size_t end = 0U;
    for (unsigned level = 0U; level < levels; ++level) {
        auto const row_bytes = compressed ? ((width + 3U) / 4U) * block_bytes : width * rgba_components;
        auto const row_count = compressed ? (height + 3U) / 4U : height;
        result.mips.push_back({.width = width, .height = height, .row_bytes = row_bytes, .row_count = row_count, .offset = end});
        end += static_cast<std::size_t>(row_bytes) * row_count;
        width = std::max(1U, width / 2U);
        height = std::max(1U, height / 2U);
    }

    output = std::move(result);
    return end;
}
}

TextureProduct cached_texture_product(std::span<std::uint8_t const> encoded, TextureProductSettings settings,
                                      DerivedDataOptions const& cache) {
    auto const [width, height] = platform::texture_image_dimensions(encoded);
    if (!width || !height || width > maximum_texture_extent || height > maximum_texture_extent)
        throw std::invalid_argument("Invalid dimensions for a sampled texture.");
    RgbaImage extent{width, height, {}};
    while (settings.max_dimension && std::max(extent.width, extent.height) > settings.max_dimension) {
        extent.width = std::max(1U, extent.width / 2);
        extent.height = std::max(1U, extent.height / 2);
    }
    TextureProduct result;
    auto const     size = layout_texture(result, extent, settings);
    auto const     key = cache_settings(extent, settings);
    auto const     generate = [&] {
        auto disabled = cache;
        disabled.enabled = false;
        return build_texture_product(decoded_texture(encoded, 0, disabled), settings, disabled).bytes;
    };
    result.bytes = derived_bytes({.product = "encoded-texture-product",
                                  .product_version = product_version,
                                  .builder_version = builder_version(extent, settings),
                                  .input = encoded,
                                  .settings = key},
                                 cache, generate);
    if (result.bytes.size() != size)
        result.bytes = generate();
    if (result.bytes.size() != size)
        throw std::runtime_error("Texture payload does not match image dimensions.");
    return result;
}

TextureProduct build_texture_product(RgbaImage const& image, TextureProductSettings settings, DerivedDataOptions const& cache) {
    validate_texture_product_input(image, settings);

    if (settings.max_dimension && std::max(image.width, image.height) > settings.max_dimension) {
        auto scaled = downsample(image, settings.color_space);
        while (std::max(scaled.width, scaled.height) > settings.max_dimension)
            scaled = downsample(scaled, settings.color_space);
        return build_texture_product(scaled, settings, cache);
    }
    TextureProduct result;
    auto const     end = layout_texture(result, image, settings);
    auto const     levels = static_cast<unsigned>(result.mips.size());
    bool const     compressed = settings.compression != TextureCompression::None;
    // Keep uncompressed mip zero in the decoded-image cache only.
    auto const build_offset = compressed ? 0U : image.pixels.size();
    if (build_offset == end) {
        result.bytes = image.pixels;
        return result;
    }
    auto const generate = [&] {
        std::vector<std::uint8_t> bytes(end - build_offset);
        // A cap must drop levels without changing stored codes. Use the same
        // double-precision sRGB reduction as the cap path even on power-of-two
        // images: float transfer can round across a half-code boundary.
        if (!compressed && settings.color_space == TextureColorSpace::Linear && std::has_single_bit(image.width) &&
            std::has_single_bit(image.height)) {
            DirectX::Image        input{image.width,      image.height,        DXGI_FORMAT_R8G8B8A8_UNORM,
                                        image.width * 4U, image.pixels.size(), const_cast<uint8_t*>(image.pixels.data())};
            DirectX::ScratchImage chain;
            if (FAILED(DirectX::GenerateMipMaps(input, DirectX::TEX_FILTER_BOX | DirectX::TEX_FILTER_FORCE_NON_WIC, levels, chain)) ||
                chain.GetPixelsSize() != end) {
                throw std::runtime_error("DirectXTex mip generation failed");
            }
            std::memcpy(bytes.data(), chain.GetPixels() + build_offset, bytes.size());
            return bytes;
        }
        RgbaImage mip;
        for (unsigned level = 0U; level < levels; ++level) {
            if (level != 0U) {
                mip = downsample(level == 1U ? image : mip, settings.color_space);
            }
            auto const& layout = result.mips[level];
            if (layout.offset < build_offset) {
                continue;
            }
            auto* target = bytes.data() + (layout.offset - build_offset);
            if (compressed) {
                block_compression::encode(level != 0U ? mip : image, settings.compression, target, layout.row_bytes);
            } else {
                std::ranges::copy(mip.pixels, target);
            }
        }
        return bytes;
    };
    auto const stable_settings = cache_settings(image, settings);
    auto       built = derived_bytes({.product = "texture-mip-chain",
                                      .product_version = product_version,
                                      .builder_version = builder_version(image, settings),
                                      .input = image.pixels,
                                      .settings = stable_settings},
                                     cache, generate);
    if (built.size() != end - build_offset) {
        built = generate();
    }
    if (compressed) {
        result.bytes = std::move(built);
    } else {
        result.bytes.reserve(end);
        static_cast<void>(result.bytes.insert(result.bytes.end(), image.pixels.begin(), image.pixels.end()));
        static_cast<void>(result.bytes.insert(result.bytes.end(), built.begin(), built.end()));
    }
    return result;
}
TextureProduct build_hdr_texture_product(core::LinearImage const& image, bool const generate_mips, unsigned max_dimension) {
    if (image.width == 0 || image.height == 0 || image.width > maximum_texture_extent || image.height > maximum_texture_extent ||
        image.pixels.size() != std::size_t(image.width) * image.height * rgba_components ||
        !std::ranges::all_of(image.pixels, [](float value) { return std::isfinite(value); })) {
        throw std::invalid_argument("A float texture needs valid dimensions and finite RGBA samples.");
    }
    TextureProduct result{
        .settings = {.color_space = TextureColorSpace::Linear, .generate_mips = generate_mips, .max_dimension = max_dimension},
        .float_pixels = true,
        .mips = {},
        .bytes = {}};
    core::LinearImage mip;
    auto const*       current = &image;
    for (;;) {
        if (!max_dimension || std::max(current->width, current->height) <= max_dimension) {
            auto const offset = result.bytes.size();
            auto const byte_count = current->pixels.size() * sizeof(float);
            result.bytes.resize(offset + byte_count);
            std::memcpy(result.bytes.data() + offset, current->pixels.data(), byte_count);
            result.mips.push_back({.width = current->width,
                                   .height = current->height,
                                   .row_bytes = current->width * rgba_components * static_cast<unsigned>(sizeof(float)),
                                   .row_count = current->height,
                                   .offset = offset});
            if (!generate_mips || (current->width == 1 && current->height == 1))
                break;
        }
        unsigned const    width = std::max(1U, current->width / 2U), height = std::max(1U, current->height / 2U);
        core::LinearImage next{width, height, std::vector<float>(std::size_t(width) * height * rgba_components)};
        double const      area = double(current->width) * current->height;
        for (unsigned y = 0; y < height; ++y)
            for (unsigned x = 0; x < width; ++x) {
                unsigned const                      left = x * current->width, right = left + current->width;
                unsigned const                      top = y * current->height, bottom = top + current->height;
                std::array<double, rgba_components> sum{};
                for (unsigned sy = top / height; sy * height < bottom; ++sy) {
                    unsigned const covered_y = std::min(bottom, (sy + 1U) * height) - std::max(top, sy * height);
                    for (unsigned sx = left / width; sx * width < right; ++sx) {
                        unsigned const covered_x = std::min(right, (sx + 1U) * width) - std::max(left, sx * width);
                        auto const     at = (std::size_t(sy) * current->width + sx) * rgba_components;
                        double const   weight = double(covered_x) * covered_y;
                        for (unsigned c = 0; c < rgba_components; ++c)
                            sum[c] += current->pixels[at + c] * weight;
                    }
                }
                auto const at = (std::size_t(y) * width + x) * rgba_components;
                for (unsigned c = 0; c < rgba_components; ++c)
                    next.pixels[at + c] = static_cast<float>(sum[c] / area);
            }
        mip = std::move(next);
        current = &mip;
    }
    return result;
}

namespace {
using Vector = std::array<double, 3>;
struct NormalPair {
    Vector xyz, encoded;
};
NormalPair interpolate(NormalPair a, NormalPair const& b, double t) {
    for (unsigned c = 0; c < 3; ++c) {
        a.xyz[c] += (b.xyz[c] - a.xyz[c]) * t;
        a.encoded[c] += (b.encoded[c] - a.encoded[c]) * t;
    }
    return a;
}

// The CPU codec decodes actual blocks. Only two strips are needed at
// once, even on large sources. Keep four extra rows for bilinear neighbors.
class NormalRows {
public:
    NormalRows(TextureProduct const& reference, TextureProduct const& candidate, unsigned level)
        : raw_(reference), product_(candidate), mip_(level) {}
    auto const& layout() const { return product_.mips.at(mip_); }

    NormalPair center(unsigned x, unsigned y) {
        auto const& mip = layout();
        if (!strip_.GetPixels() || y < first_ || y >= first_ + rows_) {
            first_ = y / 64 * 64;
            rows_ = std::min(68U, mip.height - first_);
            auto const     stride = mip.row_bytes;
            auto const     start = mip.offset + (first_ / 4) * stride;
            DirectX::Image image{mip.width,
                                 rows_,
                                 block_compression::format(product_.settings.compression),
                                 stride,
                                 static_cast<std::size_t>((rows_ + 3) / 4) * stride,
                                 const_cast<std::uint8_t*>(product_.bytes.data() + start)};
            // BC7 decodes to exact UNORM8 codes. Keep those codes so
            // cancellation at tangent Z does not inherit float roundoff.
            auto const format =
                product_.settings.compression == TextureCompression::BC7 ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_R32G32B32A32_FLOAT;
            if (FAILED(DirectX::Decompress(image, format, strip_))) {
                throw std::runtime_error("Could not decode a cooked normal product.");
            }
        }
        auto const* src = raw_.bytes.data() + raw_.mips.at(mip_).offset + 4 * (std::size_t(y) * mip.width + x);
        auto const* row = strip_.GetImage(0, 0, 0);
        auto const* data = row->pixels + (y - first_) * row->rowPitch;
        auto const  unpack = [](std::uint8_t const* p) -> Vector {
            return {(p[0] - 127.5) / 127.5, (p[1] - 127.5) / 127.5, (p[2] - 127.5) / 127.5};
        };
        if (row->format == DXGI_FORMAT_R8G8B8A8_UNORM)
            return {unpack(src), unpack(data + 4 * x)};
        auto const* pixel = reinterpret_cast<float const*>(data) + 4 * x;
        return {unpack(src), {2. * pixel[0] - 1., 2. * pixel[1] - 1., 0}};
    }

    NormalPair linear(double u, double v) {
        auto const&    mip = layout();
        auto const     x = std::clamp(u * mip.width - .5, 0., double(mip.width - 1));
        auto const     y = std::clamp(v * mip.height - .5, 0., double(mip.height - 1));
        unsigned const left = static_cast<unsigned>(x), top = static_cast<unsigned>(y);
        auto const row = [&](unsigned j) { return interpolate(center(left, j), center(std::min(mip.width - 1, left + 1), j), x - left); };
        return interpolate(row(top), row(std::min(mip.height - 1, top + 1)), y - top);
    }

private:
    TextureProduct const& raw_;
    TextureProduct const& product_;
    unsigned              mip_, first_ = 0, rows_ = 0;
    DirectX::ScratchImage strip_;
};

NormalProductError normal_error(TextureProduct const& raw, TextureProduct const& product) {
    double             minimum = 1;
    NormalProductError result;
    auto const         compare = [&](NormalPair pair) {
        auto& [a, b] = pair;
        if (product.settings.compression == TextureCompression::BC5) {
            b[2] = std::sqrt(std::max(0., 1 - b[0] * b[0] - b[1] * b[1]));
        }
        // Interpolation of exactly opposite codes can leave numerical noise.
        auto const sign = [](double z) { return (z > 1e-12) - (z < -1e-12); };
        result.sign_changes += sign(a[2]) != sign(b[2]);
        auto const dot = [](Vector const& x, Vector const& y) { return x[0] * y[0] + x[1] * y[1] + x[2] * y[2]; };
        auto const aa = dot(a, a), bb = dot(b, b);
        // Same degenerate-vector fallback as the unperturbed tangent frame.
        if (aa <= 1e-12)
            a = {0, 0, 1};
        if (bb <= 1e-12)
            b = {0, 0, 1};
        minimum = std::min(minimum, dot(a, b) / std::sqrt(dot(a, a) * dot(b, b)));
    };
    for (unsigned level = 0; level < product.mips.size(); ++level) {
        NormalRows  fine(raw, product, level), coarse(raw, product, level + 1);
        auto const& extent = fine.layout();
        for (unsigned y = 0; y < extent.height; ++y) {
            for (unsigned x = 0; x < extent.width; ++x) {
                compare(fine.center(x, y));
                if (level + 1 < product.mips.size()) {
                    double const u = (x + .75) / extent.width, v = (y + 1.) / extent.height;
                    compare(interpolate(fine.linear(u, v), coarse.linear(u, v), .5));
                }
            }
        }
    }
    result.worst_degrees = std::acos(std::clamp(minimum, -1., 1.)) * 180 / std::numbers::pi;
    return result;
}
} // namespace

bool has_negative_normal_z(platform::RgbaImage const& image) {
    for (std::size_t i = 2; i < image.pixels.size(); i += 4) {
        if (image.pixels[i] < 128)
            return true;
    }
    return false;
}

NormalSelection measure_normal_products(Texture2DAsset const& texture, double limit_degrees) {
    using enum TextureCompression;
    auto const      image = decoded_texture(texture.image->bytes());
    NormalSelection result{.limit_degrees = limit_degrees};
    result.negative_source = has_negative_normal_z(image);
    auto const cook = [&](TextureCompression codec) {
        return build_texture_product(image, {TextureColorSpace::Linear, codec, texture.generate_mips, texture.max_dimension},
                                     {.enabled = false});
    };
    auto const raw = cook(None);
    result.xyz_bytes = raw.bytes.size();
    if (!result.negative_source) {
        result.bc5 = normal_error(raw, cook(BC5));
    }
    auto const bc7 = cook(BC7);
    result.block_bytes = bc7.bytes.size();
    result.bc7 = normal_error(raw, bc7);
    return result;
}

void reflect_normal_map_v(core::RgbaImage& image, bool reconstruct_positive_z) {
    auto& pixels = image.pixels;
    for (std::size_t offset = 0; offset + 3 < pixels.size(); offset += 4) {
        pixels[offset + 1] = 255 - pixels[offset + 1];
        if (reconstruct_positive_z) {
            double const x = pixels[offset] / 127.5 - 1;
            double const y = pixels[offset + 1] / 127.5 - 1;
            double const z = std::sqrt(std::max(0.0, 1 - x * x - y * y));
            pixels[offset + 2] = static_cast<std::uint8_t>(std::lround((z * 0.5 + 0.5) * 255));
        }
    }
}
} // namespace tajs::assets
