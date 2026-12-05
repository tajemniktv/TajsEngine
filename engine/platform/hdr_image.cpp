#include "engine/platform/hdr_image.h"
#include "engine/core/log.h"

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

namespace tajs::platform
    {
    namespace
        {
        constexpr std::size_t max_header_bytes = 64 * 1024;
        constexpr std::size_t max_pixels       = 32 * 1024 * 1024;
        constexpr unsigned    max_extent       = 16'384;
        constexpr std::size_t max_file_bytes   = max_header_bytes + 4 * max_extent + 8 * max_pixels;
        constexpr unsigned    rgba_components  = 4;
        using RgbePixel                        = std::array <std::uint8_t, rgba_components>;
        using Bytes                            = std::span <const std::uint8_t>;

        const auto rgbe_scale = []
            {
            std::array < float, 256 > scales{};
            for (unsigned exponent = 1; exponent < scales . size(); ++exponent)
                {
                scales[exponent] = std::ldexp(1.0f, static_cast <int>(exponent) - 136);
                }
            return scales;
            }();

        std::string_view header_line(Bytes & data, std::size_t & remaining_header)
            {
            const auto available = data . first(std::min(data . size(), remaining_header));
            const auto newline   = std::ranges::find(available, static_cast <std::uint8_t>('\n'));
            if (newline == available . end())
                {
                throw std::runtime_error("The Radiance HDR header is incomplete or exceeds 64 KiB.");
                }
            const auto       length = static_cast <std::size_t>(newline - available . begin());
            std::string_view line(reinterpret_cast <const char *>(data . data()), length);
            data             = data . subspan(length + 1);
            remaining_header -= length + 1;
            if (line . ends_with('\r'))
                {
                line . remove_suffix(1);
                }
            return line;
            }

        struct ScanAxis
            {
            unsigned extent;
            bool     horizontal;
            bool     reverse;

            unsigned coordinate(unsigned index) const { return reverse ? extent - index - 1 : index; }
            };

        ScanAxis parse_axis(std::string_view axis, std::string_view dimension)
            {
            if (axis . size() != 2 || (axis[0] != '+' && axis[0] != '-') || (axis[1] != 'X' && axis[1] != 'Y'))
                {
                throw std::runtime_error("Invalid axis in the Radiance HDR resolution line.");
                }
            unsigned   extent          = 0;
            const auto end             = dimension . data() + dimension . size();
            const auto [parsed, error] = std::from_chars(dimension . data(), end, extent);
            if (error != std::errc{} || parsed != end || !extent || extent > max_extent)
                {
                throw std::runtime_error("Radiance HDR dimensions must be between 1 and 16384 pixels.");
                }
            // Canonical storage increases X to the right and rows downward, opposite to Radiance's Y axis.
            const bool horizontal = axis[1] == 'X';
            return {extent, horizontal, horizontal ? axis[0] == '-' : axis[0] == '+'};
            }

        std::array <ScanAxis, 2> parse_resolution(std::string_view line)
            {
            std::istringstream fields{std::string(line)};
            fields . imbue(std::locale::classic());
            std::string major_axis, major_size, minor_axis, minor_size, extra;
            if (!(fields >> major_axis >> major_size >> minor_axis >> minor_size) || fields >> extra)
                {
                throw std::runtime_error("Invalid Radiance HDR resolution line.");
                }
            const auto major = parse_axis(major_axis, major_size);
            const auto minor = parse_axis(minor_axis, minor_size);
            if (major . horizontal == minor . horizontal)
                {
                throw std::runtime_error("The Radiance HDR resolution line must contain an X and a Y axis.");
                }
            return {major, minor};
            }

        Bytes consume(Bytes & data, std::size_t length)
            {
            if (length > data . size())
                {
                throw std::runtime_error("Truncated Radiance HDR scanline.");
                }
            const auto bytes = data . first(length);
            data             = data . subspan(length);
            return bytes;
            }

        RgbePixel consume_pixel(Bytes & data)
            {
            const auto pixel = consume(data, rgba_components);
            return {pixel[0], pixel[1], pixel[2], pixel[3]};
            }

        void decode_legacy(Bytes & data, std::span <RgbePixel> scanline, RgbePixel first)
            {
            std::size_t filled       = 0;
            unsigned    repeat_shift = 0;
            auto        pixel        = first;
            for (;;)
                {
                if (pixel[0] == 1 && pixel[1] == 1 && pixel[2] == 1)
                    {
                    if (filled == 0 || repeat_shift >= 32)
                        {
                        throw std::runtime_error("Invalid legacy Radiance HDR run marker.");
                        }
                    const auto repeat = static_cast <std::uint64_t>(pixel[3]) << repeat_shift;
                    if (repeat > scanline . size() - filled)
                        {
                        throw std::runtime_error("Legacy Radiance HDR run extends beyond the scanline.");
                        }
                    const auto previous = scanline[filled - 1];
                    std::fill_n(scanline . data() + filled, static_cast <std::size_t>(repeat), previous);
                    filled       += static_cast <std::size_t>(repeat);
                    repeat_shift += 8;
                    }
                else
                    {
                    scanline[filled++] = pixel;
                    repeat_shift       = 0;
                    }
                if (filled == scanline . size())
                    {
                    return;
                    }
                pixel = consume_pixel(data);
                }
            }

        void decode_scanline(Bytes & data, std::span <RgbePixel> scanline)
            {
            const auto first = consume_pixel(data);
            if (scanline . size() < 8 || first[0] != 2 || first[1] != 2 || first[2] >= 128)
                {
                decode_legacy(data, scanline, first);
                return;
                }

            const auto length = (static_cast <unsigned>(first[2]) << 8) | first[3];
            if (length != scanline . size())
                {
                throw std::runtime_error("Radiance HDR scanline length does not match the resolution.");
                }
            for (unsigned channel = 0; channel < rgba_components; ++channel)
                {
                std::size_t filled = 0;
                while (filled < scanline . size())
                    {
                    const unsigned code     = consume(data, 1)[0];
                    const bool     repeated = code > 128;
                    const unsigned count    = repeated ? code - 128 : code;
                    if (count == 0 || count > scanline . size() - filled)
                        {
                        throw std::runtime_error("Invalid Radiance HDR run or literal packet.");
                        }
                    const auto values = consume(data, repeated ? 1 : count);
                    for (unsigned i = 0; i < count; ++i)
                        {
                        scanline[filled++][channel] = values[repeated ? 0 : i];
                        }
                    }
                }
            }
        } // namespace

    LinearImage decode_radiance_hdr(std::span <const std::uint8_t> encoded)
        {
        if (encoded . size() > max_file_bytes)
            {
            throw std::invalid_argument("The Radiance HDR file exceeds the supported encoded size.");
            }
        auto       header_budget = max_header_bytes;
        const auto magic         = header_line(encoded, header_budget);
        if (magic != "#?RADIANCE" && magic != "#?RGBE")
            {
            throw std::invalid_argument("Expected a Radiance RGBE .hdr file.");
            }
        bool supported_format = false;
        for (auto line = header_line(encoded, header_budget); !line . empty(); line = header_line(encoded, header_budget))
            {
            if (line . starts_with("FORMAT="))
                {
                if (line != "FORMAT=32-bit_rle_rgbe" || supported_format)
                    {
                    throw std::invalid_argument("The Radiance HDR header must declare the 32-bit_rle_rgbe format once.");
                    }
                supported_format = true;
                }
            }
        if (!supported_format)
            {
            throw std::invalid_argument("The Radiance HDR header is missing the 32-bit_rle_rgbe format declaration.");
            }
        const auto [major, minor] = parse_resolution(header_line(encoded, header_budget));
        const auto pixels         = static_cast <std::size_t>(major . extent) * minor . extent;
        if (pixels > max_pixels)
            {
            throw std::invalid_argument("The Radiance HDR image exceeds the 32 Mi-pixel decode limit.");
            }
        if (encoded . size() < static_cast <std::size_t>(major . extent) * rgba_components)
            {
            throw std::runtime_error("The Radiance HDR file contains fewer bytes than its scanline headers require.");
            }

        LinearImage image{
                major . horizontal ? major . extent : minor . extent,
                major . horizontal ? minor . extent : major . extent,
                std::vector <float>(pixels * rgba_components)
                };
        std::vector <RgbePixel> scanline(minor . extent);
        for (unsigned row = 0; row < major . extent; ++row)
            {
            decode_scanline(encoded, scanline);
            const auto major_coordinate = major . coordinate(row);
            for (unsigned column = 0; column < minor . extent; ++column)
                {
                const auto   minor_coordinate = minor . coordinate(column);
                const auto   x                = major . horizontal ? major_coordinate : minor_coordinate;
                const auto   y                = major . horizontal ? minor_coordinate : major_coordinate;
                const auto   target           = (static_cast <std::size_t>(y) * image . width + x) * rgba_components;
                const auto & source           = scanline[column];
                const float  scale            = rgbe_scale[source[3]];
                // RGBE stores the mantissa bin. Radiance reconstructs its midpoint.
                image . pixels[target]        = (source[0] + 0.5f) * scale;
                image . pixels[target + 1]    = (source[1] + 0.5f) * scale;
                image . pixels[target + 2]    = (source[2] + 0.5f) * scale;
                image . pixels[target + 3]    = 1.0f;
                }
            }
        return image;
        }

    LinearImage read_radiance_hdr(const std::filesystem::path & path) try
        {
        std::ifstream input(path, std::ios::binary | std::ios::ate);
        if (!input)
            {
            throw std::runtime_error("Could not open the Radiance HDR image.");
            }
        const auto length = static_cast <std::streamoff>(input . tellg());
        if (length <= 0 || static_cast <std::uint64_t>(length) > max_file_bytes)
            {
            throw std::invalid_argument("The Radiance HDR file is empty or exceeds the supported encoded size.");
            }
        std::vector <std::uint8_t> encoded(static_cast <std::size_t>(length));
        input . seekg(0);
        if (!input . read(reinterpret_cast <char *>(encoded . data()), static_cast <std::streamsize>(encoded . size())))
            {
            throw std::runtime_error("Could not read the Radiance HDR image.");
            }
        auto image = decode_radiance_hdr(encoded);
        core::log_path(core::LogLevel::Info, "assets", "Loaded Radiance HDR image", path);
        return image;
        }
    catch (const std::exception & error)
        {
        core::log_path(core::LogLevel::Error, "assets", "Could not load Radiance HDR image", path, error . what());
        throw;
        }

    void write_pfm(const std::filesystem::path & path, const LinearImage & image)
        {
        static_assert(std::endian::native == std::endian::little && sizeof(float) == 4 && std::numeric_limits <float>::is_iec559);
        const auto pixels = static_cast <std::size_t>(image . width) * image . height;
        if (!pixels || image . pixels . size() % rgba_components != 0 || image . pixels . size() / rgba_components != pixels)
            {
            throw std::invalid_argument("PFM image dimensions do not match the number of RGBA float samples.");
            }

        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        if (!output)
            {
            throw std::runtime_error("Could not open the PFM destination.");
            }
        output . imbue(std::locale::classic());
        output << "PF\n" << image . width << ' ' << image . height << "\n-1.0\n";
        constexpr unsigned  rgb_components = 3;
        std::vector <float> row(static_cast <std::size_t>(image . width) * rgb_components);
        for (unsigned y = image . height; y != 0; --y)
            {
            const auto offset = static_cast <std::size_t>(y - 1) * image . width * rgba_components;
            for (unsigned x = 0; x < image . width; ++x)
                {
                std::copy_n(
                            image . pixels . data() + offset + static_cast <std::size_t>(x) * rgba_components,
                            rgb_components,
                            row . data() + static_cast <std::size_t>(x) * rgb_components
                           );
                }
            if (!output . write(reinterpret_cast <const char *>(row . data()), static_cast <std::streamsize>(row . size() * sizeof(float))))
                {
                throw std::runtime_error("Could not write the raw PFM image data.");
                }
            }
        output . close();
        if (!output)
            {
            throw std::runtime_error("Could not finish writing the PFM image.");
            }
        }
    } // namespace tajs::platform
