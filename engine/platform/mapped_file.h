#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <iosfwd>

namespace tajs::platform {
// A stable, read-only view. The last owner releases the mapping and file.
class MappedFile {
public:
    MappedFile() = default;
    explicit MappedFile(std::filesystem::path const& path);
    static MappedFile snapshot(std::span<std::uint8_t const> bytes);
    std::span<std::uint8_t const> bytes() const;

private:
    struct Storage;
    std::shared_ptr<Storage> storage_;
};
void write_blocks(std::ostream& output, std::span<std::uint8_t const> bytes);
} // namespace tajs::platform
