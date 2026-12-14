#pragma once
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <vector>
#include <cstdint>

namespace tajs::project {
// Borrowed synchronous codec callbacks. Detached documents embed their own bytes.
struct ObjectAccess {
    using Bytes = std::vector<std::uint8_t>;
    std::filesystem::path                                                  root;
    std::function<Bytes(std::string const&, std::uint64_t)>                read;
    std::function<void(std::string const&, std::span<std::uint8_t const>)> write;
    ObjectAccess() = default;
    ObjectAccess(std::filesystem::path const& path) : root(path) {}
};
}
