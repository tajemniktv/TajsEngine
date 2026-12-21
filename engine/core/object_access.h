#pragma once
#include <filesystem>
#include <istream>
#include <memory>
#include <functional>
#include <span>
#include <string>
#include <vector>
#include <cstdint>

namespace tajs::project {
// Borrowed synchronous codec callbacks. Detached documents embed their own bytes.
struct ObjectAccess {
    using Bytes = std::vector<std::uint8_t>;
    std::filesystem::path                                                           root;
    std::function<Bytes(std::string const&, std::uint64_t)>                         read;
    std::function<void(std::string const&, std::span<std::uint8_t const>)>          write;
    std::function<std::unique_ptr<std::istream>(std::string const&, std::uint64_t)> stream;
    // Retain an immutable object already present in the destination catalog.
    std::function<bool(std::string const&, std::uint64_t)> retain;
    ObjectAccess() = default;
    ObjectAccess(std::filesystem::path const& path) : root(path) {}
};
}
