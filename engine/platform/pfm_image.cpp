#include "engine/platform/pfm_image.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <string>

namespace tajs::platform {
std::vector<std::uint8_t> encode_pfm(core::LinearImage const& image) {
    if (image.width == 0 || image.height == 0 || image.width > 16384 || image.height > 16384 ||
        std::size_t(image.width) * image.height > 32ULL * 1024 * 1024 ||
        image.pixels.size() != std::size_t(image.width) * image.height * 4U) {
        throw std::invalid_argument("PFM dimensions or RGBA input size are invalid or exceed the 32 megapixel limit.");
    }
    std::string const         header = "PF\n" + std::to_string(image.width) + " " + std::to_string(image.height) + "\n-1.0\n";
    std::vector<std::uint8_t> bytes(header.begin(), header.end());
    bytes.reserve(header.size() + std::size_t(image.width) * image.height * 3U * sizeof(float));
    for (unsigned y = image.height; y != 0; --y)
        for (unsigned x = 0; x < image.width; ++x) {
            auto const source = (std::size_t(y - 1U) * image.width + x) * 4U;
            for (unsigned c = 0; c < 3U; ++c) {
                float const value = image.pixels[source + c];
                if (!std::isfinite(value))
                    throw std::invalid_argument("PFM samples must be finite.");
                auto encoded = std::bit_cast<std::array<std::uint8_t, sizeof(float)>>(value);
                if constexpr (std::endian::native == std::endian::big)
                    std::ranges::reverse(encoded);
                bytes.insert(bytes.end(), encoded.begin(), encoded.end());
            }
        }
    return bytes;
}

core::LinearImage decode_pfm(std::span<std::uint8_t const> bytes, bool require_nonnegative) {
    std::size_t offset = 0;
    auto const  line = [&]() {
        for (;;) {
            auto const first = offset;
            while (offset < bytes.size() && bytes[offset] != '\n')
                ++offset;
            if (offset == bytes.size() || offset > 64 * 1024)
                throw std::invalid_argument("PFM header is incomplete or excessive.");
            std::string value(reinterpret_cast<char const*>(bytes.data() + first), offset - first);
            ++offset;
            if (!value.empty() && value.back() == '\r')
                value.pop_back();
            if (!value.empty() && value.front() != '#')
                return value;
        }
    };
    auto const magic = line();
    if (magic != "PF" && magic != "Pf")
        throw std::invalid_argument("PFM needs the PF or Pf signature.");
    unsigned           width = 0, height = 0;
    std::istringstream dimensions(line());
    dimensions.imbue(std::locale::classic());
    std::string extra;
    if (!(dimensions >> width >> height) || dimensions >> extra || width == 0 || height == 0 || width > 16384 || height > 16384 ||
        std::size_t(width) * height > 32ULL * 1024 * 1024) {
        throw std::invalid_argument("PFM dimensions are invalid or exceed the 32 megapixel limit.");
    }
    float              scale = 0;
    std::istringstream scale_text(line());
    scale_text.imbue(std::locale::classic());
    if (!(scale_text >> scale) || scale_text >> extra || !std::isfinite(scale) || scale == 0) {
        throw std::invalid_argument("PFM scale must be finite and nonzero.");
    }
    std::size_t const channels = magic == "PF" ? 3U : 1U;
    if (bytes.size() - offset != std::size_t(width) * height * channels * sizeof(float)) {
        throw std::invalid_argument("PFM float payload does not match its dimensions.");
    }
    bool const big = scale > 0;
    scale = std::abs(scale);
    core::LinearImage image{width, height, std::vector<float>(std::size_t(width) * height * 4U)};
    for (unsigned y = 0; y < height; ++y)
        for (unsigned x = 0; x < width; ++x) {
            std::array<float, 3> rgb{};
            for (std::size_t c = 0; c < channels; ++c) {
                std::array<std::uint8_t, sizeof(float)> value{};
                std::copy_n(bytes.begin() + static_cast<std::ptrdiff_t>(offset), sizeof(float), value.begin());
                offset += sizeof(float);
                if (big != (std::endian::native == std::endian::big))
                    std::ranges::reverse(value);
                float f = 0;
                std::memcpy(&f, value.data(), sizeof(float));
                f *= scale;
                if (!std::isfinite(f) || (require_nonnegative && f < 0)) {
                    throw std::invalid_argument(require_nonnegative ? "PFM environment radiance must be finite and nonnegative."
                                                                    : "PFM height samples must be finite.");
                }
                rgb[c] = f;
            }
            if (channels == 1)
                rgb[1] = rgb[2] = rgb[0];
            auto const destination = (std::size_t(height - y - 1) * width + x) * 4;
            std::copy(rgb.begin(), rgb.end(), image.pixels.begin() + static_cast<std::ptrdiff_t>(destination));
            image.pixels[destination + 3] = 1;
        }
    return image;
}
} // namespace tajs::platform
