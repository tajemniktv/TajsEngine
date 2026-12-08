#include "engine/platform/hdr_image.h"
#include "engine/core/log.h"
#include "engine/platform/exr_image.h"
#include "engine/platform/pfm_image.h"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <fstream>
#include <limits>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace tajs::platform {
bool is_hdr_image(std::span<std::uint8_t const> encoded) noexcept {
    std::string_view const signature(reinterpret_cast<char const*>(encoded.data()), std::min<std::size_t>(encoded.size(), 16U));
    return is_exr_image(encoded) || signature.starts_with("#?RADIANCE") || signature.starts_with("#?RGBE") ||
           signature.starts_with("PF\n") || signature.starts_with("Pf\n") || signature.starts_with("PF\r") || signature.starts_with("Pf\r");
}

LinearImage decode_hdr_image(std::span<std::uint8_t const> encoded, bool const convert_chromaticities) {
    if (is_exr_image(encoded))
        return decode_exr_image(encoded, convert_chromaticities);
    if (encoded.size() >= 3 && encoded[0] == 'P' && (encoded[1] == 'F' || encoded[1] == 'f'))
        return decode_pfm(encoded, false);
    return decode_radiance_hdr(encoded);
}

namespace {
constexpr std::size_t max_header_bytes = std::size_t{64} * 1024U;
constexpr std::size_t max_pixels = std::size_t{32} * 1024U * 1024U;
constexpr unsigned    max_extent = 16'384U;
constexpr std::size_t max_file_bytes = max_header_bytes + std::size_t{4} * max_extent + 8U * max_pixels;
constexpr unsigned    rgba_components = 4U;
using RgbePixel = std::array<std::uint8_t, rgba_components>;
using Bytes = std::span<std::uint8_t const>;

auto const rgbe_scale = [] {
    std::array<float, 256U> scales{};
    for (unsigned exponent = 1U; exponent < scales.size(); ++exponent) {
        scales[exponent] = std::ldexp(1.0F, static_cast<int>(exponent) - 136);
    }
    return scales;
}();

std::string_view header_line(Bytes& data, std::size_t& remaining_header) {
    auto const available = data.first(std::min(data.size(), remaining_header));
    auto const newline = std::ranges::find(available, static_cast<std::uint8_t>('\n'));
    if (newline == available.end()) {
        throw std::runtime_error("The Radiance HDR header is incomplete or exceeds 64 KiB.");
    }
    auto const       length = static_cast<std::size_t>(newline - available.begin());
    std::string_view line(reinterpret_cast<char const*>(data.data()), length);
    data = data.subspan(length + 1U);
    remaining_header -= length + 1U;
    if (line.ends_with('\r')) {
        line.remove_suffix(1U);
    }
    return line;
}

struct ScanAxis {
    unsigned extent;
    bool     horizontal;
    bool     reverse;

    [[nodiscard]] unsigned coordinate(unsigned const index) const { return reverse ? extent - index - 1U : index; }
};

ScanAxis parse_axis(std::string_view const axis, std::string_view const dimension) {
    if (axis.size() != 2U || (axis[0U] != '+' && axis[0U] != '-') || (axis[1U] != 'X' && axis[1U] != 'Y')) {
        throw std::runtime_error("Invalid axis in the Radiance HDR resolution line.");
    }
    unsigned          extent = 0U;
    auto const* const first = dimension.data();
    auto const* const end = first + dimension.size();
    if (auto const [parsed, error] = std::from_chars(first, end, extent);
        error != std::errc{} || parsed != end || extent == 0U || extent > max_extent) {
        throw std::runtime_error("Radiance HDR dimensions must be between 1 and 16384 pixels.");
    }
    // Canonical storage increases X to the right and rows downward, opposite to Radiance's Y axis.
    bool const horizontal = axis[1U] == 'X';
    return {.extent = extent, .horizontal = horizontal, .reverse = horizontal ? axis[0U] == '-' : axis[0U] == '+'};
}

std::array<ScanAxis, 2U> parse_resolution(std::string_view const line) {
    std::istringstream fields{std::string(line)};
    static_cast<void>(fields.imbue(std::locale::classic()));
    std::string major_axis, major_size, minor_axis, minor_size;
    if (std::string extra; !(fields >> major_axis >> major_size >> minor_axis >> minor_size) || fields >> extra) {
        throw std::runtime_error("Invalid Radiance HDR resolution line.");
    }
    auto const major = parse_axis(major_axis, major_size);
    auto const minor = parse_axis(minor_axis, minor_size);
    if (major.horizontal == minor.horizontal) {
        throw std::runtime_error("The Radiance HDR resolution line must contain an X and a Y axis.");
    }
    return {major, minor};
}

Bytes consume(Bytes& data, std::size_t const length) {
    if (length > data.size()) {
        throw std::runtime_error("Truncated Radiance HDR scanline.");
    }
    auto const bytes = data.first(length);
    data = data.subspan(length);
    return bytes;
}

RgbePixel consume_pixel(Bytes& data) {
    auto const pixel = consume(data, rgba_components);
    return {pixel[0U], pixel[1U], pixel[2U], pixel[3U]};
}

void decode_legacy(Bytes& data, std::span<RgbePixel> scanline, RgbePixel const first) {
    std::size_t filled = 0U;
    unsigned    repeat_shift = 0U;
    auto        pixel = first;
    for (;;) {
        if (pixel[0U] == 1U && pixel[1U] == 1U && pixel[2U] == 1U) {
            if (filled == 0U || repeat_shift >= 32U) {
                throw std::runtime_error("Invalid legacy Radiance HDR run marker.");
            }
            auto const repeat = static_cast<std::uint64_t>(pixel[3U]) << repeat_shift;
            if (repeat > scanline.size() - filled) {
                throw std::runtime_error("Legacy Radiance HDR run extends beyond the scanline.");
            }
            auto const previous = scanline[filled - 1U];
            static_cast<void>(std::fill_n(scanline.data() + filled, repeat, previous));
            filled += repeat;
            repeat_shift += 8U;
        } else {
            scanline[filled++] = pixel;
            repeat_shift = 0U;
        }
        if (filled == scanline.size()) {
            return;
        }
        pixel = consume_pixel(data);
    }
}

void decode_scanline(Bytes& data, std::span<RgbePixel> scanline) {
    auto const first = consume_pixel(data);
    if (scanline.size() < 8U || first[0U] != 2U || first[1U] != 2U || first[2U] >= 128U) {
        decode_legacy(data, scanline, first);
        return;
    }

    if (auto const length = (static_cast<unsigned>(first[2U]) << 8U) | static_cast<unsigned>(first[3U]); length != scanline.size()) {
        throw std::runtime_error("Radiance HDR scanline length does not match the resolution.");
    }
    for (unsigned channel = 0U; channel < rgba_components; ++channel) {
        std::size_t filled = 0U;
        while (filled < scanline.size()) {
            unsigned const code = consume(data, 1U)[0U];
            bool const     repeated = code > 128U;
            unsigned const count = repeated ? code - 128U : code;
            if (count == 0U || count > scanline.size() - filled) {
                throw std::runtime_error("Invalid Radiance HDR run or literal packet.");
            }
            auto const values = consume(data, repeated ? 1U : count);
            for (unsigned i = 0U; i < count; ++i) {
                scanline[filled++][channel] = values[repeated ? 0U : i];
            }
        }
    }
}
} // namespace

LinearImage decode_radiance_hdr(std::span<std::uint8_t const> encoded) {
    if (encoded.size() > max_file_bytes) {
        throw std::invalid_argument("The Radiance HDR file exceeds the supported encoded size.");
    }
    auto header_budget = max_header_bytes;
    if (auto const magic = header_line(encoded, header_budget); magic != "#?RADIANCE" && magic != "#?RGBE") {
        throw std::invalid_argument("Expected a Radiance RGBE .hdr file.");
    }
    bool supported_format = false;
    for (auto line = header_line(encoded, header_budget); !line.empty(); line = header_line(encoded, header_budget)) {
        if (line.starts_with("FORMAT=")) {
            if (line != "FORMAT=32-bit_rle_rgbe" || supported_format) {
                throw std::invalid_argument("The Radiance HDR header must declare the 32-bit_rle_rgbe format once.");
            }
            supported_format = true;
        }
    }
    if (!supported_format) {
        throw std::invalid_argument("The Radiance HDR header is missing the 32-bit_rle_rgbe format declaration.");
    }
    auto const [major, minor] = parse_resolution(header_line(encoded, header_budget));
    auto const pixels = static_cast<std::size_t>(major.extent) * minor.extent;
    if (pixels > max_pixels) {
        throw std::invalid_argument("The Radiance HDR image exceeds the 32 Mi-pixel decode limit.");
    }
    if (encoded.size() < static_cast<std::size_t>(major.extent) * rgba_components) {
        throw std::runtime_error("The Radiance HDR file contains fewer bytes than its scanline headers require.");
    }

    LinearImage            image{.width = major.horizontal ? major.extent : minor.extent,
                                 .height = major.horizontal ? minor.extent : major.extent,
                                 .pixels = std::vector<float>(pixels * rgba_components)};
    std::vector<RgbePixel> scanline(minor.extent);
    for (unsigned row = 0U; row < major.extent; ++row) {
        decode_scanline(encoded, scanline);
        auto const major_coordinate = major.coordinate(row);
        for (unsigned column = 0U; column < minor.extent; ++column) {
            auto const  minor_coordinate = minor.coordinate(column);
            auto const  x = major.horizontal ? major_coordinate : minor_coordinate;
            auto const  y = major.horizontal ? minor_coordinate : major_coordinate;
            auto const  target = (static_cast<std::size_t>(y) * image.width + x) * rgba_components;
            auto const& source = scanline[column];
            float const scale = rgbe_scale[source[3U]];
            // RGBE stores the mantissa bin. Radiance reconstructs its midpoint.
            image.pixels[target] = (static_cast<float>(source[0U]) + 0.5f) * scale;
            image.pixels[target + 1U] = (static_cast<float>(source[1U]) + 0.5f) * scale;
            image.pixels[target + 2U] = (static_cast<float>(source[2U]) + 0.5f) * scale;
            image.pixels[target + 3U] = 1.0f;
        }
    }
    return image;
}

LinearImage read_radiance_hdr(std::filesystem::path const& path) try {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) {
        throw std::runtime_error("Could not open the Radiance HDR image.");
    }
    auto const length = static_cast<std::streamoff>(input.tellg());
    if (length <= 0 || static_cast<std::uint64_t>(length) > max_file_bytes) {
        throw std::invalid_argument("The Radiance HDR file is empty or exceeds the supported encoded size.");
    }
    std::vector<std::uint8_t> encoded(static_cast<std::size_t>(length));
    if (!input.seekg(0) || !input.read(reinterpret_cast<char*>(encoded.data()), static_cast<std::streamsize>(encoded.size())) ||
        input.peek() != std::char_traits<char>::eof() || input.bad()) {
        throw std::runtime_error("Could not read the Radiance HDR image.");
    }
    auto image = decode_radiance_hdr(encoded);
    log_path(core::LogLevel::Info, "assets", "Loaded Radiance HDR image", path);
    return image;
} catch (std::exception const& error) {
    log_path(core::LogLevel::Error, "assets", "Could not load Radiance HDR image", path, error.what());
    throw;
}

std::vector<std::uint8_t> encode_radiance_hdr(LinearImage const& image) {
    auto const count = std::size_t(image.width) * image.height;
    if (image.width == 0 || image.height == 0 || image.width > max_extent || image.height > max_extent || count > max_pixels ||
        image.pixels.size() != count * 4U) {
        throw std::invalid_argument("HDR image dimensions do not match its RGBA pixels or exceed the image limit.");
    }
    std::string const header =
        "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y " + std::to_string(image.height) + " +X " + std::to_string(image.width) + "\n";
    std::vector<std::uint8_t> output(header.begin(), header.end());
    output.reserve(header.size() + count * 4U + image.height * (4U + image.width / 128U + 1U) * 4U);
    std::vector<RgbePixel> row(image.width);
    for (unsigned y = 0; y < image.height; ++y) {
        for (unsigned x = 0; x < image.width; ++x) {
            auto const  offset = (std::size_t(y) * image.width + x) * 4U;
            float const r = image.pixels[offset], g = image.pixels[offset + 1], b = image.pixels[offset + 2];
            if (!std::isfinite(r) || !std::isfinite(g) || !std::isfinite(b) || r < 0 || g < 0 || b < 0) {
                throw std::invalid_argument("HDR encoding requires finite nonnegative radiance.");
            }
            float const maximum = std::max({r, g, b});
            if (maximum < 1e-32F) {
                row[x] = {};
                continue;
            }
            int         exponent = 0;
            float const factor = std::frexp(maximum, &exponent) * 256.F / maximum;
            if (exponent + 128 > 255)
                throw std::invalid_argument("Radiance exceeds the RGBE exponent range.");
            row[x] = {static_cast<std::uint8_t>(r * factor), static_cast<std::uint8_t>(g * factor), static_cast<std::uint8_t>(b * factor),
                      static_cast<std::uint8_t>(exponent + 128)};
        }
        if (image.width < 8U || image.width > 32767U) {
            for (auto const& pixel : row)
                output.insert(output.end(), pixel.begin(), pixel.end());
        } else {
            output.insert(output.end(), {2, 2, static_cast<std::uint8_t>(image.width >> 8U), static_cast<std::uint8_t>(image.width)});
            for (unsigned channel = 0; channel < 4U; ++channel) {
                for (unsigned x = 0; x < image.width;) {
                    unsigned const length = std::min(128U, image.width - x);
                    output.push_back(static_cast<std::uint8_t>(length));
                    for (unsigned i = 0; i < length; ++i)
                        output.push_back(row[x++][channel]);
                }
            }
        }
    }
    return output;
}

void write_pfm(std::filesystem::path const& path, LinearImage const& image) {
    static_assert(std::endian::native == std::endian::little && sizeof(float) == 4U && std::numeric_limits<float>::is_iec559);
    if (auto const pixels = static_cast<std::size_t>(image.width) * image.height;
        pixels == 0U || image.pixels.size() % rgba_components != 0U || image.pixels.size() / rgba_components != pixels) {
        throw std::invalid_argument("PFM image dimensions do not match the number of RGBA float samples.");
    }

    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) {
        throw std::runtime_error("Could not open the PFM destination.");
    }
    static_cast<void>(output.imbue(std::locale::classic()));
    output << "PF\n" << image.width << ' ' << image.height << "\n-1.0\n";
    constexpr unsigned rgb_components = 3U;
    std::vector<float> row(static_cast<std::size_t>(image.width) * rgb_components);
    for (unsigned y = image.height; y != 0U; --y) {
        auto const offset = static_cast<std::size_t>(y - 1U) * image.width * rgba_components;
        for (unsigned x = 0U; x < image.width; ++x) {
            static_cast<void>(std::copy_n(image.pixels.data() + offset + static_cast<std::size_t>(x) * rgba_components, rgb_components,
                                          row.data() + static_cast<std::size_t>(x) * rgb_components));
        }
        if (!output.write(reinterpret_cast<char const*>(row.data()), static_cast<std::streamsize>(row.size() * sizeof(float)))) {
            throw std::runtime_error("Could not write the raw PFM image data.");
        }
    }
    output.close();
    if (!output) {
        throw std::runtime_error("Could not finish writing the PFM image.");
    }
}
} // namespace tajs::platform
