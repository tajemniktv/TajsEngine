#pragma once

#include <cstdint>
#include <filesystem>
#include <vector>

namespace tajs::platform
    {
    void write_png(
            const std::filesystem::path & path,
            unsigned                      width,
            unsigned                      height,
            std::vector <std::uint8_t>    rgba
            );
    } // namespace tajs::platform
