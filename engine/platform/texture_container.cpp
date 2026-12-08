#include "engine/platform/texture_container.h"

#include <basisu_transcoder.h>
#include <webp/decode.h>

#include <algorithm>
#include <array>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <string_view>

namespace tajs::platform {
namespace {
constexpr std::array<std::uint8_t, 12> ktx2_signature{0xabU, 0x4bU, 0x54U, 0x58U, 0x20U, 0x32U, 0x30U, 0xbbU, 0x0dU, 0x0aU, 0x1aU, 0x0aU};
constexpr unsigned                     max_texture_extent = 16'384U;

ImageExtent checked_extent(unsigned const width, unsigned const height) {
    if (width == 0U || height == 0U || width > max_texture_extent || height > max_texture_extent) {
        throw std::invalid_argument("A compressed texture must have dimensions between 1 and 16384 pixels.");
    }
    return {width, height};
}

WebPBitstreamFeatures webp_features(std::span<std::uint8_t const> const encoded) {
    WebPBitstreamFeatures result{};
    if (!is_webp_image(encoded) || WebPGetFeatures(encoded.data(), encoded.size(), &result) != VP8_STATUS_OK) {
        throw std::invalid_argument("The WebP texture header is malformed or truncated.");
    }
    if (result.has_animation != 0) {
        throw std::invalid_argument("Animated WebP images are not static material textures.");
    }
    static_cast<void>(checked_extent(static_cast<unsigned>(result.width), static_cast<unsigned>(result.height)));
    return result;
}

void initialize_ktx2(basist::ktx2_transcoder& decoder, std::span<std::uint8_t const> const encoded) {
    static std::once_flag initialization;
    std::call_once(initialization, [] { basist::basisu_transcoder_init(); });
    if (!is_ktx2_image(encoded) || encoded.size() > std::numeric_limits<std::uint32_t>::max() ||
        !decoder.init(encoded.data(), static_cast<std::uint32_t>(encoded.size()))) {
        throw std::invalid_argument("The Basis KTX2 texture is malformed or uses an unsupported format.");
    }
    if ((!decoder.is_etc1s() && !decoder.is_uastc()) || decoder.get_faces() != 1U || decoder.get_layers() > 1U ||
        static_cast<std::uint32_t>(decoder.get_header().m_pixel_depth) != 0U) {
        throw std::invalid_argument("Material KTX2 textures must be 2D Basis ETC1S or UASTC LDR images.");
    }
    static_cast<void>(checked_extent(decoder.get_width(), decoder.get_height()));
}

std::string_view ktx2_text(basisu::uint8_vec const& value) {
    std::size_t size = value.size();
    // Basis appends its own NUL after the complete value read from the file.
    // Remove that sentinel and, if present, the source string terminator.
    // Additional or embedded NULs remain visible to the metadata validators.
    for (unsigned removed = 0U; removed < 2U && size != 0U && value[size - 1U] == 0U; ++removed) {
        --size;
    }
    return {reinterpret_cast<char const*>(value.data()), size};
}

void apply_ktx2_metadata(RgbaImage& image, basist::ktx2_transcoder const& decoder) {
    // Normalize KTX's explicit orientation to the engine's top-left row order.
    if (auto const* metadata = decoder.find_key("KTXorientation")) {
        auto const orientation = ktx2_text(*metadata);
        if (orientation.size() != 2U || (orientation[0] != 'r' && orientation[0] != 'l') ||
            (orientation[1] != 'd' && orientation[1] != 'u')) {
            throw std::invalid_argument("The KTX2 texture has an invalid 2D orientation.");
        }
        if (orientation[1] == 'u') {
            auto const row_bytes = static_cast<std::size_t>(image.width) * 4U;
            for (unsigned y = 0U; y < image.height / 2U; ++y) {
                auto* upper = image.pixels.data() + y * row_bytes;
                auto* lower = image.pixels.data() + (image.height - y - 1U) * row_bytes;
                std::swap_ranges(upper, upper + row_bytes, lower);
            }
        }
        if (orientation[0] == 'l') {
            for (unsigned y = 0U; y < image.height; ++y) {
                for (unsigned x = 0U; x < image.width / 2U; ++x) {
                    auto* left = image.pixels.data() + (static_cast<std::size_t>(y) * image.width + x) * 4U;
                    auto* right = image.pixels.data() + (static_cast<std::size_t>(y) * image.width + image.width - x - 1U) * 4U;
                    std::swap_ranges(left, left + 4U, right);
                }
            }
        }
    }
    if (auto const* metadata = decoder.find_key("KTXswizzle")) {
        auto const swizzle = ktx2_text(*metadata);
        if (swizzle.size() != 4U || !std::ranges::all_of(swizzle, [](char channel) {
                return std::string_view("rgba01").find(channel) != std::string_view::npos;
            })) {
            throw std::invalid_argument("The KTX2 texture has an invalid channel swizzle.");
        }
        for (std::size_t pixel = 0U; pixel < image.pixels.size(); pixel += 4U) {
            std::array<std::uint8_t, 6> const channels{
                image.pixels[pixel], image.pixels[pixel + 1U], image.pixels[pixel + 2U], image.pixels[pixel + 3U], 0U, 255U};
            for (std::size_t channel = 0U; channel < 4U; ++channel) {
                image.pixels[pixel + channel] = channels[std::string_view("rgba01").find(swizzle[channel])];
            }
        }
    }
}
} // namespace

bool is_ktx2_image(std::span<std::uint8_t const> const encoded) noexcept {
    return encoded.size() >= ktx2_signature.size() && std::equal(ktx2_signature.begin(), ktx2_signature.end(), encoded.begin());
}

bool is_webp_image(std::span<std::uint8_t const> const encoded) noexcept {
    return encoded.size() >= 12U && std::string_view(reinterpret_cast<char const*>(encoded.data()), 4U) == "RIFF" &&
           std::string_view(reinterpret_cast<char const*>(encoded.data() + 8U), 4U) == "WEBP";
}

ImageExtent compressed_texture_dimensions(std::span<std::uint8_t const> const encoded) {
    if (is_webp_image(encoded)) {
        auto const features = webp_features(encoded);
        return {static_cast<unsigned>(features.width), static_cast<unsigned>(features.height)};
    }
    basist::ktx2_transcoder decoder;
    initialize_ktx2(decoder, encoded);
    return {decoder.get_width(), decoder.get_height()};
}

RgbaImage decode_compressed_texture(std::span<std::uint8_t const> const encoded) {
    if (is_webp_image(encoded)) {
        auto const features = webp_features(encoded);
        RgbaImage  result{.width = static_cast<unsigned>(features.width), .height = static_cast<unsigned>(features.height), .pixels = {}};
        result.pixels.resize(static_cast<std::size_t>(result.width) * result.height * 4U);
        if (!WebPDecodeRGBAInto(encoded.data(), encoded.size(), result.pixels.data(), result.pixels.size(),
                                static_cast<int>(result.width * 4U))) {
            throw std::invalid_argument("The WebP texture pixel data is malformed or truncated.");
        }
        return result;
    }
    basist::ktx2_transcoder decoder;
    initialize_ktx2(decoder, encoded);
    RgbaImage  result{.width = decoder.get_width(), .height = decoder.get_height(), .pixels = {}};
    auto const pixels = result.width * result.height;
    result.pixels.resize(static_cast<std::size_t>(pixels) * 4U);
    if (!decoder.start_transcoding() || decoder.is_video() ||
        !decoder.transcode_image_level(0U, 0U, 0U, result.pixels.data(), pixels, basist::transcoder_texture_format::cTFRGBA32)) {
        throw std::invalid_argument("The Basis KTX2 texture pixel data is malformed, truncated, or animated.");
    }
    apply_ktx2_metadata(result, decoder);
    return result;
}
} // namespace tajs::platform
