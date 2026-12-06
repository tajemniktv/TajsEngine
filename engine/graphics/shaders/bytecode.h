#pragma once

#include <cstddef>
#include <filesystem>
#include <vector>

namespace tajs::graphics
    {
    std::vector <std::byte> load_shader(std::filesystem::path const & path);
    } // namespace tajs::graphics
