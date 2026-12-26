#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <functional>
#include <span>
#include <string_view>

namespace tajs::project::native_files {
inline constexpr auto pack_directory = L"Packs";
inline constexpr auto transaction_directory = L".tajs-native-transaction";

struct FileEdit {
    std::filesystem::path previous;
    std::filesystem::path destination;
    std::string           contents;
};

struct PathLess {
    bool operator()(std::filesystem::path const& left, std::filesystem::path const& right) const;
};

std::string path_text(std::filesystem::path const& path);
std::filesystem::path utf8_path(std::string_view text);
bool same_path(std::filesystem::path const& left, std::filesystem::path const& right);
std::optional<std::filesystem::path> relative_to(std::filesystem::path const& path, std::filesystem::path const& root);
std::optional<std::filesystem::path> path_after_folder_move(std::filesystem::path const& path, std::filesystem::path const& source,
                                                            std::filesystem::path const& destination);
unsigned long file_attributes(std::filesystem::path const& path);
bool present(std::filesystem::path const& path);
// Missing paths can represent catalog-only folders. An existing item may
// be renamed, but history must never move a replacement at the same path.
struct FileIdentity {
    std::uint64_t volume, index;
    bool operator==(FileIdentity const&) const = default;
};
std::optional<FileIdentity> file_identity(std::filesystem::path const& path);
bool invalid_filename_character(wchar_t value);
bool reserved_filename(std::filesystem::path const& name);
std::filesystem::path project_path(std::filesystem::path const& root, std::filesystem::path const& path, bool allow_root = false);
std::string read_text(std::filesystem::path const& path);

// Recovery and all snapshots used for publication are protected by this project-wide lock.
void with_transaction_lock(std::filesystem::path const& root, std::function<void()> const& action);
void check_edits(std::span<FileEdit const> edits);
void move_file(std::filesystem::path const& from, std::filesystem::path const& to);
} // namespace tajs::project::native_files
