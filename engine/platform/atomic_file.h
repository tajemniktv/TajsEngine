#pragma once

#include <filesystem>
#include <functional>
#include <iosfwd>

namespace tajs::platform
    {
    // Publishes a complete file only after the writer finishes successfully.
    void write_atomic_file(const std::filesystem::path & path, const std::function <void(std::ostream &)> & write);
    } // namespace tajs::platform
