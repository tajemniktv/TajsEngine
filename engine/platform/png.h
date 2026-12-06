#pragma once

#include <cstdint>
#include <filesystem>
#include <vector>

namespace tajs::platform
    {
    void write_png(
            std::filesystem::path const & path,
            unsigned                      width,
            unsigned                      height,
            std::vector <std::uint8_t>    rgba
            );
    } // namespace tajs::platform
