#pragma once

#include <filesystem>
#include <functional>
#include <iosfwd>

namespace tajs::platform
    {
    // Publishes a complete file only after the writer finishes successfully.
    void write_atomic_file(std::filesystem::path const & path, std::function <void(std::ostream &)> const & write);
    } // namespace tajs::platform
