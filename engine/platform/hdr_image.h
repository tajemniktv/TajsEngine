#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>

namespace tajs::platform
    {
    struct LinearImage
        {
        unsigned            width  = 0;
        unsigned            height = 0;
        std::vector <float> pixels;
        };

    // Decode stored linear RGBE values to top-down RGBA, with alpha one. Color and exposure metadata are ignored.
    LinearImage decode_radiance_hdr(std::span <const std::uint8_t> encoded);
    LinearImage read_radiance_hdr(const std::filesystem::path & path);

    // PFM stores bottom-up, little-endian RGB float samples with unit scale. Alpha is omitted.
    void write_pfm(const std::filesystem::path & path, const LinearImage & image);
    } // namespace tajs::platform
