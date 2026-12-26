#include "engine/platform/native_file_transaction.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <format>
#include <iomanip>
#include <limits>
#include <set>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <unordered_set>

namespace tajs::project::native_files {
namespace fs = std::filesystem;

std::string path_text(fs::path const& path) {
    auto const text = path.generic_u8string();
    return {text.begin(), text.end()};
}

fs::path utf8_path(std::string_view text) { return {std::u8string(text.begin(), text.end())}; }

static int compare_paths(fs::path const& a, fs::path const& b) {
    // Native manifests use generic separators. Compare Windows spellings without resolving filesystem identity.
    auto left = a;
    auto right = b;
    left.make_preferred();
    right.make_preferred();
    return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE);
}

bool same_path(fs::path const& a, fs::path const& b) { return compare_paths(a, b) == CSTR_EQUAL; }

bool PathLess::operator()(fs::path const& a, fs::path const& b) const { return compare_paths(a, b) == CSTR_LESS_THAN; }

// Compare components, so Content2 is never treated as a child of Content.
std::optional<fs::path> relative_to(fs::path const& path, fs::path const& root) {
    auto cursor = path.begin();
    for (auto const& part : root) {
        if (cursor == path.end() || !same_path(*cursor, part)) {
            return std::nullopt;
        }
        ++cursor;
    }
    fs::path relative;
    for (; cursor != path.end(); ++cursor) {
        relative /= *cursor;
    }
    return relative;
}

[[noreturn]] static void file_error(char const* operation, fs::path const& path, DWORD const error) {
    throw fs::filesystem_error(operation, path, {static_cast<int>(error), std::system_category()});
}

unsigned long file_attributes(fs::path const& path) {
    if (DWORD const attributes = GetFileAttributesW(path.c_str()); attributes != INVALID_FILE_ATTRIBUTES) {
        return attributes;
    }
    DWORD const error = GetLastError();
    if (error == static_cast<DWORD>(ERROR_FILE_NOT_FOUND) || error == static_cast<DWORD>(ERROR_PATH_NOT_FOUND)) {
        return INVALID_FILE_ATTRIBUTES;
    }
    file_error("Inspect project path", path, error);
}

bool present(fs::path const& path) { return file_attributes(path) != INVALID_FILE_ATTRIBUTES; }

std::optional<FileIdentity> file_identity(fs::path const& path) {
    if (!present(path)) {
        return std::nullopt;
    }
    HANDLE const file = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                    OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        file_error("Open project item for identification", path, GetLastError());
    }
    BY_HANDLE_FILE_INFORMATION info{};
    auto const                 error = GetFileInformationByHandle(file, &info) ? ERROR_SUCCESS : GetLastError();
    CloseHandle(file);
    if (error != ERROR_SUCCESS) {
        file_error("Identify project item", path, error);
    }
    return FileIdentity{info.dwVolumeSerialNumber, (std::uint64_t{info.nFileIndexHigh} << 32U) | info.nFileIndexLow};
}

bool invalid_filename_character(wchar_t const value) {
    return value < L'\x20' || std::wstring_view(L"<>:\"/\\|?*").find(value) != std::wstring_view::npos;
}

bool reserved_filename(fs::path const& part) {
    auto const&    filename = part.native();
    fs::path const stem(filename.substr(0U, filename.find(L'.')));
    for (auto const reserved : {L"CON", L"PRN", L"AUX", L"NUL", L"CONIN$", L"CONOUT$"}) {
        if (same_path(stem, reserved)) {
            return true;
        }
    }
    auto const& name = stem.native();
    return name.size() == 4U && std::wstring_view(L"123456789\u00b9\u00b2\u00b3").contains(name.back()) &&
           (same_path(name.substr(0U, 3U), L"COM") || same_path(name.substr(0U, 3U), L"LPT"));
}

static void check_project_path_components(fs::path const& root, fs::path const& relative) {
    auto current = root;
    for (auto const& part : relative) {
        if (auto const& name = part.native(); name.empty() || name.ends_with(L'.') || name.ends_with(L' ') ||
                                              std::ranges::any_of(name, invalid_filename_character) || reserved_filename(part)) {
            throw std::invalid_argument("Invalid project path component: " + path_text(part));
        }
        current /= part;
        if (DWORD const attributes = file_attributes(current);
            attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0U) {
            throw std::invalid_argument("Project authoring paths must not traverse links or junctions: " + path_text(current));
        }
    }
}

fs::path project_path(fs::path const& root, fs::path const& path, bool const allow_root) {
    if (path.has_root_path() && !path.is_absolute()) {
        throw std::invalid_argument("Project paths must be local or absolute.");
    }
    auto full = (path.is_absolute() ? path : root / path).lexically_normal().make_preferred();
    if (!full.has_filename() && full != full.root_path()) {
        full = full.parent_path();
    }
    auto const relative = relative_to(full, root);
    if (!relative.has_value() || (!allow_root && relative->empty())) {
        throw std::invalid_argument("Project path is outside the project: " + path_text(path));
    }
    if (!relative->empty() && (same_path(*relative->begin(), transaction_directory) || same_path(*relative->begin(), pack_directory))) {
        throw std::invalid_argument("The project path is reserved for native asset storage: " + path_text(path));
    }
    check_project_path_components(root, *relative);
    return full;
}

class ProjectLock {
public:
    explicit ProjectLock(fs::path const& root) {
        // Keep the mutex name short and stable for different spellings of the same Windows path.
        auto const&  path = root.native();
        std::wstring folded(path.size(), L'\0');
        if (LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, path.data(), static_cast<int>(path.size()), folded.data(),
                          static_cast<int>(folded.size()), nullptr, nullptr, 0) == 0) {
            file_error("Normalize the project lock name", root, GetLastError());
        }
        std::uint64_t key = 14695981039346656037ULL;
        for (wchar_t const character : folded) {
            key ^= static_cast<std::uint16_t>(character);
            key *= 1099511628211ULL;
        }
        auto const name = std::format(L"Global\\TajsEngineNativeAssets-{0:016x}", key);
        handle_ = CreateMutexW(nullptr, FALSE, name.c_str());
        if (handle_ == nullptr) {
            file_error("Open project authoring lock", root, GetLastError());
        }
        if (DWORD const acquired = WaitForSingleObject(handle_, INFINITE);
            acquired != static_cast<DWORD>(WAIT_OBJECT_0) && acquired != static_cast<DWORD>(WAIT_ABANDONED)) {
            DWORD const error = GetLastError();
            static_cast<void>(CloseHandle(handle_));
            file_error("Acquire project authoring lock", root, error);
        }
    }

    ~ProjectLock() {
        static_cast<void>(ReleaseMutex(handle_));
        static_cast<void>(CloseHandle(handle_));
    }

    ProjectLock(ProjectLock const&) = delete;
    ProjectLock& operator=(ProjectLock const&) = delete;

private:
    HANDLE handle_;
};

std::string read_text(fs::path const& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (file.fail()) {
        throw std::runtime_error("Could not open " + path_text(path));
    }
    auto const size = file.tellg();
    if (size < 0 || static_cast<std::uintmax_t>(size) > std::string{}.max_size()) {
        throw std::runtime_error("Could not read the file size of " + path_text(path));
    }
    std::string text(static_cast<std::size_t>(size), '\0');
    if (file.seekg(0).fail() || file.read(text.data(), static_cast<std::streamsize>(text.size())).fail() ||
        file.peek() != std::char_traits<char>::eof() || file.bad()) {
        throw std::runtime_error("Could not read the complete file: " + path_text(path));
    }
    return text;
}

void move_file(fs::path const& from, fs::path const& to) {
    if (MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_WRITE_THROUGH) == FALSE) {
        std::error_code const error(static_cast<int>(GetLastError()), std::system_category());
        throw fs::filesystem_error("Move native project file", from, to, error);
    }
}

static bool native_extension(fs::path const& path) {
    auto const suffix = path.extension();
    return same_path(suffix, L".tasset") || same_path(suffix, L".tproject") || same_path(suffix, L".tscene");
}

void check_edits(std::span<FileEdit const> edits) {
    std::set<fs::path, PathLess> sources, destinations;
    for (auto const& edit : edits) {
        if ((edit.previous.empty() && edit.destination.empty()) ||
            (!edit.previous.empty() && (!native_extension(edit.previous) || !sources.insert(edit.previous).second)) ||
            (!edit.destination.empty() && (!native_extension(edit.destination) || !destinations.insert(edit.destination).second))) {
            throw std::invalid_argument("The transaction contains conflicting or unsupported project paths.");
        }
    }
}

void with_transaction_lock(fs::path const& root, std::function<void()> const& action) {
    ProjectLock const lock(root);
    action();
}

std::optional<fs::path> path_after_folder_move(fs::path const& path, fs::path const& source, fs::path const& destination) {
    if (auto const relative = relative_to(path, source)) {
        return relative->empty() ? destination : destination / *relative;
    }
    return std::nullopt;
}
} // namespace tajs::project::native_files
