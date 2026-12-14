#include "engine/platform/native_file_transaction.h"

#include "engine/core/log.h"
#include "engine/platform/atomic_file.h"
#include "engine/platform/parallel_files.h"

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
    if (!relative->empty() &&
        (same_path(*relative->begin(), transaction_directory) || same_path(*relative->begin(), native_bulk_directory_name))) {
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

static void write_text(fs::path const& path, std::string_view const contents) {
    platform::write_atomic_file(
        path, [&](std::ostream& file) { static_cast<void>(file.write(contents.data(), static_cast<std::streamsize>(contents.size()))); });
}

void move_file(fs::path const& from, fs::path const& to) {
    if (MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_WRITE_THROUGH) == FALSE) {
        std::error_code const error(static_cast<int>(GetLastError()), std::system_category());
        throw fs::filesystem_error("Move native project file", from, to, error);
    }
}

static fs::path staged_path(fs::path const& directory, std::wstring_view const prefix, std::size_t const index) {
    return directory / (std::wstring(prefix) + std::to_wstring(index));
}

static bool native_extension(fs::path const& path) {
    auto const suffix = path.extension();
    return same_path(suffix, L".tasset") || same_path(suffix, L".tproject") || same_path(suffix, L".tscene");
}

void check_edits(std::span<FileEdit const> edits) {
    std::set<fs::path, PathLess> paths;
    for (auto const& edit : edits) {
        if ((edit.previous.empty() && edit.destination.empty()) ||
            (!edit.previous.empty() && (!native_extension(edit.previous) || !paths.insert(edit.previous).second)) ||
            (!edit.destination.empty() && !same_path(edit.previous, edit.destination) &&
             (!native_extension(edit.destination) || !paths.insert(edit.destination).second))) {
            throw std::invalid_argument("The transaction contains conflicting or unsupported project paths.");
        }
    }
}

static std::vector<FileEdit> read_journal(fs::path const& root, fs::path const& journal) {
    std::istringstream contents(read_text(journal));
    if (std::string signature; std::getline(contents, signature).fail() || signature != "tajs_native_transaction 1") {
        throw std::runtime_error("Invalid native project transaction journal.");
    }
    std::vector<FileEdit> edits;
    std::string           line;
    while (std::getline(contents, line)) {
        std::istringstream fields(line);
        std::string        previous, destination;
        if (contents.eof() || (fields >> std::quoted(previous) >> std::quoted(destination)).fail() ||
            (previous.empty() && destination.empty()) || !(fields >> std::ws).eof()) {
            throw std::runtime_error("Invalid native project transaction operation.");
        }
        edits.push_back({.previous = previous.empty() ? fs::path{} : project_path(root, utf8_path(previous)),
                         .destination = destination.empty() ? fs::path{} : project_path(root, utf8_path(destination)),
                         .contents = {}});
    }
    if (!contents.eof() || contents.bad() || edits.empty()) {
        throw std::runtime_error("Incomplete native project transaction journal.");
    }
    check_edits(edits);
    return edits;
}

static bool transaction_payload(std::wstring_view name) {
    // write_atomic_file may leave a PID/sequence temporary file if the process is interrupted.
    if (name.starts_with(L"journal.") || name.starts_with(L"committed.")) {
        return name.ends_with(L".tmp");
    }
    if (!name.starts_with(L"old-") && !name.starts_with(L"new-")) {
        return false;
    }
    name.remove_prefix(4U);
    auto const suffix = name.find(L'.');
    auto const index = name.substr(0U, suffix);
    return !index.empty() && index.find_first_not_of(L"0123456789") == std::wstring_view::npos &&
           (suffix == std::wstring_view::npos || name.ends_with(L".tmp"));
}

static void recover_transaction(fs::path const& root) {
    auto const directory = root / transaction_directory;
    if (!present(directory)) {
        return;
    }
    check_project_path_components(root, transaction_directory);
    auto const                   journal = directory / L"journal";
    auto const                   committed = directory / L"committed";
    bool const                   uncommitted = !present(committed);
    std::unordered_set<fs::path> backups;
    for (auto const& entry : fs::directory_iterator(directory)) {
        DWORD const attributes = file_attributes(entry.path());
        auto const  name = entry.path().filename().native();
        if ((attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0U ||
            (name != L"journal" && name != L"committed" && !transaction_payload(name))) {
            throw std::runtime_error("Unexpected file in the native project recovery directory: " + path_text(entry.path()));
        }
        if (uncommitted && name.starts_with(L"old-") && !name.ends_with(L".tmp")) {
            static_cast<void>(backups.insert(entry.path()));
        }
    }
    if (uncommitted) {
        auto const edits = present(journal) ? read_journal(root, journal) : std::vector<FileEdit>{};
        for (std::size_t index = 0U; index < edits.size() && !backups.empty(); ++index) {
            if (!edits[index].previous.empty()) {
                static_cast<void>(backups.erase(staged_path(directory, L"old-", index)));
            }
        }
        if (!backups.empty()) {
            throw std::runtime_error("A native project transaction backup has no journal operation.");
        }
        for (auto remaining = edits.size(); remaining != 0U; --remaining) {
            auto const  index = remaining - 1U;
            auto const& edit = edits[index];
            if (auto const backup = staged_path(directory, L"old-", index); edit.previous.empty() || present(backup)) {
                if (!edit.destination.empty() && !present(staged_path(directory, L"new-", index))) {
                    static_cast<void>(fs::remove(edit.destination));
                }
                if (!edit.previous.empty()) {
                    move_file(backup, edit.previous);
                }
            }
        }
    }
    // After rollback there are no backups left to restore. For a committed transaction,
    // keep the commit marker until all backups are gone in case cleanup is interrupted.
    static_cast<void>(fs::remove(journal));
    for (auto const& entry : fs::directory_iterator(directory)) {
        if (entry.path() != committed) {
            static_cast<void>(fs::remove(entry.path()));
        }
    }
    static_cast<void>(fs::remove(committed));
    static_cast<void>(fs::remove(directory));
}

void with_transaction_lock(fs::path const& root, std::function<void()> const& action) {
    ProjectLock const lock(root);
    recover_transaction(root);
    action();
}

// new-N is private to the transaction until the journal is published.
// Write once, without an extra temporary file and rename for each manifest.
// An interrupted pre-journal write is removed by recover_transaction.
static void stage_manifest(fs::path const& path, std::string_view contents) {
    auto const file =
        CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);
    auto const fail = [&](DWORD error) {
        throw fs::filesystem_error("Stage native manifest", path, std::error_code(static_cast<int>(error), std::system_category()));
    };
    if (file == INVALID_HANDLE_VALUE)
        fail(GetLastError());
    while (!contents.empty()) {
        auto const count = static_cast<DWORD>((std::min)(contents.size(), static_cast<std::size_t>(MAXDWORD)));
        DWORD      written = 0;
        auto const ok = WriteFile(file, contents.data(), count, &written, nullptr);
        if (!ok || written == 0) {
            auto const error = ok ? ERROR_WRITE_FAULT : GetLastError();
            CloseHandle(file);
            fail(error);
        }
        contents.remove_prefix(written);
    }
    if (!CloseHandle(file))
        fail(GetLastError());
}

static void publish_staged(fs::path const& directory, std::span<FileEdit const> edits) {
    std::set<fs::path, PathLess> directories;
    auto const                   prepare_parent = [&](fs::path const& destination) {
        auto const parent = destination.parent_path();
        if (directories.insert(parent).second) {
            static_cast<void>(fs::create_directories(parent));
        }
    };
    // Keep write-through moves in journal order. Concurrent renames in
    // the same directories contend heavily on the large-model workload.
    for (std::size_t index = 0; index < edits.size(); ++index) {
        auto const& edit = edits[index];
        if (!edit.previous.empty())
            move_file(edit.previous, staged_path(directory, L"old-", index));
        if (!edit.destination.empty()) {
            prepare_parent(edit.destination);
            move_file(staged_path(directory, L"new-", index), edit.destination);
        }
    }
}

void publish_files(fs::path const& root, std::span<FileEdit const> edits) {
    if (edits.empty()) {
        return;
    }
    using Clock = std::chrono::steady_clock;
    auto const start = Clock::now();
    check_edits(edits);
    for (auto const& edit : edits) {
        if (!edit.destination.empty() && !same_path(edit.destination, edit.previous) && present(edit.destination)) {
            throw std::runtime_error("The project destination already exists: " + path_text(edit.destination));
        }
    }
    auto const directory = root / transaction_directory;
    if (!fs::create_directory(directory)) {
        throw std::runtime_error("Could not create the native project recovery directory.");
    }
    auto const        preflight = Clock::now();
    Clock::time_point staged, journaled, moved;
    try {
        // Until the journal exists, recovery can discard all staged files.
        platform::parallel_files(edits.size(), [&](std::size_t index) {
            if (!edits[index].destination.empty()) {
                stage_manifest(staged_path(directory, L"new-", index), edits[index].contents);
            }
        });
        staged = Clock::now();
        std::ostringstream journal;
        journal.exceptions(std::ios::badbit | std::ios::failbit);
        journal << "tajs_native_transaction 1\n";
        for (std::size_t index = 0U; index < edits.size(); ++index) {
            auto const& edit = edits[index];
            auto const  previous = edit.previous.empty() ? fs::path{} : *relative_to(edit.previous, root);
            auto const  destination = edit.destination.empty() ? fs::path{} : *relative_to(edit.destination, root);
            journal << std::quoted(path_text(previous)) << ' ' << std::quoted(path_text(destination)) << '\n';
        }
        write_text(directory / L"journal", journal.view());
        journaled = Clock::now();
        publish_staged(directory, edits);
        moved = Clock::now();
        write_text(directory / L"committed", "committed\n");
    } catch (...) {
        recover_transaction(root);
        throw;
    }
    auto const committed = Clock::now();
    try {
        recover_transaction(root);
    } catch (std::exception const& error) {
        core::log_format(core::LogLevel::Warning, "assets", "Could not clear a committed project transaction: {}", error.what());
    }
    auto const finished = Clock::now();
    if (finished - start >= std::chrono::milliseconds(100)) {
        auto const ms = [](Clock::duration duration) { return std::chrono::duration<double, std::milli>(duration).count(); };
        core::log_format(core::LogLevel::Info, "assets",
                         "Native transaction ({} files) {:.1f} ms total, preflight {:.1f}, staging {:.1f}, journal {:.1f}, "
                         "moves {:.1f}, commit {:.1f}, recovery {:.1f} ms",
                         edits.size(), ms(finished - start), ms(preflight - start), ms(staged - preflight), ms(journaled - staged),
                         ms(moved - journaled), ms(committed - moved), ms(finished - committed));
    }
}

std::optional<fs::path> path_after_folder_move(fs::path const& path, fs::path const& source, fs::path const& destination) {
    if (auto const relative = relative_to(path, source)) {
        return relative->empty() ? destination : destination / *relative;
    }
    return std::nullopt;
}
} // namespace tajs::project::native_files
