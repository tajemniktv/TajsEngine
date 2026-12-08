#include "engine/platform/exr_image.h"

#include <exr.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
void require(bool passed, char const* message) {
    if (!passed)
        throw std::runtime_error(message);
}
void check(exr_result result) { require(result == EXR_SUCCESS, exr_result_string(result)); }
void rejects(auto operation, char const* message) {
    try {
        operation();
    } catch (std::invalid_argument const&) {
        return;
    }
    throw std::runtime_error(message);
}
struct Part {
    exr_part value{};
    ~Part() { exr_part_free(nullptr, &value); }
};
std::vector<std::uint8_t> encode(Part const& part, exr_compression compression) {
    exr_image image{};
    image.num_parts = 1;
    image.parts = const_cast<exr_part*>(&part.value);
    void*       data = nullptr;
    std::size_t size = 0;
    check(exr_save_to_memory(&data, &size, nullptr, &image, compression));
    std::vector<std::uint8_t> result(static_cast<std::uint8_t const*>(data), static_cast<std::uint8_t const*>(data) + size);
    std::free(data);
    return result;
}
void codec_roundtrips() {
    std::vector<float> source(5 * 3 * 4);
    for (unsigned y = 0; y < 3; ++y)
        for (unsigned x = 0; x < 5; ++x) {
            auto const at = (y * 5 + x) * 4;
            source[at] = 2 + float(x) * .25F;
            source[at + 1] = float(y) * .25F;
            source[at + 2] = -.25F;
            source[at + 3] = .5F;
        }
    for (auto type : {EXR_PIXEL_HALF, EXR_PIXEL_FLOAT}) {
        Part part;
        check(exr_rgba_float_to_part(nullptr, source.data(), 5, 3, 4, type, &part.value));
        for (auto codec : {EXR_COMPRESSION_NONE, EXR_COMPRESSION_RLE, EXR_COMPRESSION_ZIPS, EXR_COMPRESSION_ZIP, EXR_COMPRESSION_PIZ,
                           EXR_COMPRESSION_PXR24, EXR_COMPRESSION_HTJ2K32, EXR_COMPRESSION_HTJ2K256}) {
            auto const bytes = encode(part, codec);
            require(tajs::platform::is_exr_image(bytes), "EXR signature was lost.");
            auto const dimensions = tajs::platform::exr_image_dimensions(bytes);
            require(dimensions.width == 5 && dimensions.height == 3, "EXR header dimensions changed.");
            auto const image = tajs::platform::decode_exr_image(bytes);
            require(image.width == 5 && image.height == 3 && image.pixels.size() == source.size(), "EXR pixel layout changed.");
            for (std::size_t i = 0; i < source.size(); ++i) {
                require(std::abs(image.pixels[i] - source[i]) < 1e-4F,
                        "EXR reordered channels, clipped HDR/negative values, or lost alpha.");
            }
            rejects([&] { static_cast<void>(tajs::platform::decode_exr_image(std::span(bytes).first(47))); }, "Truncated EXR succeeded.");
        }
        part.value.header.part_type = EXR_PART_TILED;
        part.value.header.tiled = 1;
        part.value.header.tile_x_size = 2;
        part.value.header.tile_y_size = 2;
        part.value.header.level_mode = EXR_TILE_MIPMAP_LEVELS;
        auto const image = tajs::platform::decode_exr_image(encode(part, EXR_COMPRESSION_ZIP));
        require(image.pixels == source, "Tiled mipmapped EXR base level changed.");
    }
}
void windows_and_color() {
    std::array<float, 4> const source{1, 0, 0, .75F};
    Part                       part;
    check(exr_rgba_float_to_part(nullptr, source.data(), 1, 1, 4, EXR_PIXEL_FLOAT, &part.value));
    part.value.header.data_window = {-2, 4, -2, 4};
    part.value.header.display_window = {-3, 3, -1, 5};
    auto image = tajs::platform::decode_exr_image(encode(part, EXR_COMPRESSION_ZIP));
    require(image.width == 3 && image.height == 3 && image.pixels[16] == 1 && image.pixels[19] == .75F && image.pixels[3] == 0,
            "EXR data/display windows or transparent empty border changed.");
    float const acescg[] = {.713F, .293F, .165F, .830F, .128F, .044F, .32168F, .33767F};
    std::copy(std::begin(acescg), std::end(acescg), part.value.header.chromaticities);
    part.value.header.has_chromaticities = 1;
    auto const bytes = encode(part, EXR_COMPRESSION_NONE);
    image = tajs::platform::decode_exr_image(bytes);
    require(std::abs(image.pixels[16] - 1.70505F) < .001F && std::abs(image.pixels[17] + .13026F) < .001F &&
                std::abs(image.pixels[18] + .024F) < .001F && image.pixels[19] == .75F,
            "EXR ACEScg chromaticities or D60-to-D65 adaptation changed.");
    image = tajs::platform::decode_exr_image(bytes, false);
    require(image.pixels[16] == 1 && image.pixels[17] == 0 && image.pixels[18] == 0,
            "Numeric EXR maps received unwanted color conversion.");
}
void luminance_and_layers() {
    float const source[] = {-2, 4};
    Part        part;
    check(exr_rgba_float_to_part(nullptr, source, 2, 1, 1, EXR_PIXEL_FLOAT, &part.value));
    std::copy_n("Y", 2, part.value.header.channels[0].name);
    auto const image = tajs::platform::decode_exr_image(encode(part, EXR_COMPRESSION_PIZ), false);
    require(image.pixels == std::vector<float>({-2, -2, -2, 1, 4, 4, 4, 1}), "Luminance EXR lost signed numeric values.");
    std::copy_n("terrain.Y", 10, part.value.header.channels[0].name);
    require(tajs::platform::decode_exr_image(encode(part, EXR_COMPRESSION_ZIP), false).pixels == image.pixels,
            "A unique named EXR color layer did not resolve.");
    std::copy_n("objectId", 9, part.value.header.channels[0].name);
    rejects([&] { static_cast<void>(tajs::platform::decode_exr_image(encode(part, EXR_COMPRESSION_NONE))); },
            "An EXR without color channels was interpreted as RGB.");
}
} // namespace

int main() {
    try {
        codec_roundtrips();
        windows_and_color();
        luminance_and_layers();
        std::cout << "EXR float/half codecs, tiled mipmaps, signed/HDR samples, alpha, windows, chromaticities, and numeric maps passed.\n";
        return 0;
    } catch (std::exception const& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
