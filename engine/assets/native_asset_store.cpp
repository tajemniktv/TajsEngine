#include "engine/assets/native_asset_store.h"

#include "engine/core/log.h"
#include "engine/platform/atomic_file.h"

#include <windows.h>

#include <algorithm>
#include <fstream>
#include <format>
#include <iomanip>
#include <limits>
#include <set>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <unordered_set>

namespace tajs::assets
    {
    namespace
        {
        namespace fs = std::filesystem;

        constexpr auto transaction_directory = L".tajs-native-transaction";

        std::string path_text(fs::path const & path)
            {
            auto const text = path . generic_u8string();
            return {text . begin(), text . end()};
            }

        fs::path utf8_path(std::string_view text)
            {
            return {std::u8string(text . begin(), text . end())};
            }

        int compare_paths(fs::path const & a, fs::path const & b)
            {
            return CompareStringOrdinal(a . c_str(), -1, b . c_str(), -1, TRUE);
            }

        bool same_path(fs::path const & a, fs::path const & b)
            {
            return compare_paths(a, b) == CSTR_EQUAL;
            }

        std::size_t opened_manifest_fingerprint(std::size_t const contents, fs::path const & path)
            {
            return contents ^ (std::hash <std::wstring_view>{}(path . native()) << 1);
            }

        struct PathLess
            {
            bool operator()(fs::path const & a, fs::path const & b) const
                {
                return compare_paths(a, b) == CSTR_LESS_THAN;
                }
            };

        // Compare components, so Content2 is never treated as a child of Content.
        std::optional <fs::path> relative_to(fs::path const & path, fs::path const & root)
            {
            auto cursor = path . begin();
            for (auto const & part : root)
                {
                if (cursor == path . end() || !same_path(*cursor, part))
                    {
                    return std::nullopt;
                    }
                ++cursor;
                }
            fs::path relative;
            for (; cursor != path . end(); ++cursor)
                {
                relative /= *cursor;
                }
            return relative;
            }

        [[noreturn]] void file_error(char const * operation, fs::path const & path, DWORD const error)
            {
            throw fs::filesystem_error(operation, path, {static_cast <int>(error), std::system_category()});
            }

        DWORD file_attributes(fs::path const & path)
            {
            if (DWORD const attributes = GetFileAttributesW(path . c_str()); attributes != INVALID_FILE_ATTRIBUTES)
                {
                return attributes;
                }
            DWORD const error = GetLastError();
            if (error == static_cast <DWORD>(ERROR_FILE_NOT_FOUND) || error == static_cast <DWORD>(ERROR_PATH_NOT_FOUND))
                {
                return INVALID_FILE_ATTRIBUTES;
                }
            file_error("Inspect project path", path, error);
            }

        bool present(fs::path const & path)
            {
            return file_attributes(path) != INVALID_FILE_ATTRIBUTES;
            }

        bool invalid_filename_character(wchar_t const value)
            {
            return value < L'\x20' || std::wstring_view(L"<>:\"/\\|?*") . find(value) != std::wstring_view::npos;
            }

        bool reserved_filename(fs::path const & part)
            {
            auto const &   filename = part . native();
            fs::path const stem(filename . substr(0U, filename . find(L'.')));
            for (auto const reserved : {L"CON", L"PRN", L"AUX", L"NUL", L"CONIN$", L"CONOUT$"})
                {
                if (same_path(stem, reserved))
                    {
                    return true;
                    }
                }
            auto const & name = stem . native();
            return name . size() == 4U && std::wstring_view(L"123456789\u00b9\u00b2\u00b3") . contains(name . back()) &&
                   (same_path(name . substr(0U, 3U), L"COM") || same_path(name . substr(0U, 3U), L"LPT"));
            }

        void check_project_path_components(fs::path const & root, fs::path const & relative)
            {
            auto current = root;
            for (auto const & part : relative)
                {
                if (auto const & name = part . native(); name . empty() || name . ends_with(L'.') || name . ends_with(L' ') ||
                    std::ranges::any_of(name, invalid_filename_character) || reserved_filename(part))
                    {
                    throw std::invalid_argument("Invalid project path component: " + path_text(part));
                    }
                current /= part;
                if (DWORD const attributes = file_attributes(current);
                    attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0U)
                    {
                    throw std::invalid_argument("Project authoring paths must not traverse links or junctions: " + path_text(current));
                    }
                }
            }

        fs::path project_path(fs::path const & root, fs::path const & path, bool const allow_root = false)
            {
            if (path . has_root_path() && !path . is_absolute())
                {
                throw std::invalid_argument("Project paths must be local or absolute.");
                }
            auto full = (path . is_absolute() ? path : root / path) . lexically_normal() . make_preferred();
            if (!full . has_filename() && full != full . root_path())
                {
                full = full . parent_path();
                }
            auto const relative = relative_to(full, root);
            if (!relative . has_value() || (!allow_root && relative -> empty()))
                {
                throw std::invalid_argument("Project path is outside the project: " + path_text(path));
                }
            if (!relative -> empty() && (same_path(*relative -> begin(), transaction_directory) ||
                                         same_path(*relative -> begin(), native_bulk_directory_name)))
                {
                throw std::invalid_argument("The project path is reserved for native asset storage: " + path_text(path));
                }
            check_project_path_components(root, *relative);
            return full;
            }

        fs::path asset_filename(std::string_view const name)
            {
            auto filename = utf8_path(name) . native();
            std::ranges::replace_if(filename, invalid_filename_character, L'_');
            while (filename . ends_with(L'.') || filename . ends_with(L' '))
                {
                filename . pop_back();
                }
            if (filename . empty())
                {
                throw std::invalid_argument("The asset name must contain a valid filename character.");
                }
            if (reserved_filename(filename))
                {
                static_cast <void>(filename . insert(filename . begin(), L'_'));
                }
            return filename + L".tasset";
            }

        class ProjectLock
            {
            public:
                explicit ProjectLock(fs::path const & root)
                    {
                    // Keep the mutex name short and stable for different spellings of the same Windows path.
                    auto const & path = root . native();
                    std::wstring folded(path . size(), L'\0');
                    if (LCMapStringEx(
                                       LOCALE_NAME_INVARIANT,
                                       LCMAP_UPPERCASE,
                                       path . data(),
                                       static_cast <int>(path . size()),
                                       folded . data(),
                                       static_cast <int>(folded . size()),
                                       nullptr,
                                       nullptr,
                                       0
                                      ) == 0)
                        {
                        file_error("Normalize the project lock name", root, GetLastError());
                        }
                    std::uint64_t key = 14695981039346656037ULL;
                    for (wchar_t const character : folded)
                        {
                        key ^= static_cast <std::uint16_t>(character);
                        key *= 1099511628211ULL;
                        }
                    auto const name = std::format(L"Global\\TajsEngineNativeAssets-{0:016x}", key);
                    handle_         = CreateMutexW(nullptr, FALSE, name . c_str());
                    if (handle_ == nullptr)
                        {
                        file_error("Open project authoring lock", root, GetLastError());
                        }
                    if (DWORD const acquired = WaitForSingleObject(handle_, INFINITE);
                        acquired != static_cast <DWORD>(WAIT_OBJECT_0) && acquired != static_cast <DWORD>(WAIT_ABANDONED))
                        {
                        DWORD const error = GetLastError();
                        static_cast <void>(CloseHandle(handle_));
                        file_error("Acquire project authoring lock", root, error);
                        }
                    }

                ~ProjectLock()
                    {
                    static_cast <void>(ReleaseMutex(handle_));
                    static_cast <void>(CloseHandle(handle_));
                    }

                ProjectLock(ProjectLock const &)             = delete;
                ProjectLock & operator=(ProjectLock const &) = delete;

            private:
                HANDLE handle_;
            };

        std::string read_text(fs::path const & path)
            {
            std::ifstream file(path, std::ios::binary | std::ios::ate);
            if (file . fail())
                {
                throw std::runtime_error("Could not open " + path_text(path));
                }
            auto const size = file . tellg();
            if (size < 0 || static_cast <std::uintmax_t>(size) > std::string{} . max_size())
                {
                throw std::runtime_error("Could not read the file size of " + path_text(path));
                }
            std::string text(static_cast <std::size_t>(size), '\0');
            if (file . seekg(0) . fail() || file . read(text . data(), static_cast <std::streamsize>(text . size())) . fail() ||
                file . peek() != std::char_traits <char>::eof() || file . bad())
                {
                throw std::runtime_error("Could not read the complete file: " + path_text(path));
                }
            return text;
            }

        void write_text(fs::path const & path, std::string_view const contents)
            {
            platform::write_atomic_file(
                                        path,
                                        [&](std::ostream & file)
                                            {
                                            static_cast <void>(file . write(contents . data(), static_cast <std::streamsize>(contents . size())));
                                            }
                                       );
            }

        void move_file(fs::path const & from, fs::path const & to)
            {
            if (MoveFileExW(from . c_str(), to . c_str(), MOVEFILE_WRITE_THROUGH) == FALSE)
                {
                std::error_code const error(static_cast <int>(GetLastError()), std::system_category());
                throw fs::filesystem_error("Move native project file", from, to, error);
                }
            }

        struct FileEdit
            {
            fs::path    previous;
            fs::path    destination;
            std::string contents;
            };

        fs::path staged_path(fs::path const & directory, std::wstring_view const prefix, std::size_t const index)
            {
            return directory / (std::wstring(prefix) + std::to_wstring(index));
            }

        bool native_extension(fs::path const & path)
            {
            auto const suffix = path . extension();
            return same_path(suffix, L".tasset") || same_path(suffix, L".tproject") || same_path(suffix, L".tlevel");
            }

        void check_edits(std::span <FileEdit const> edits)
            {
            std::set <fs::path, PathLess> paths;
            for (auto const & edit : edits)
                {
                if ((!edit . previous . empty() && (!native_extension(edit . previous) || !paths . insert(edit . previous) . second)) ||
                    (!edit . destination . empty() && !same_path(edit . previous, edit . destination) &&
                     (!native_extension(edit . destination) || !paths . insert(edit . destination) . second)))
                    {
                    throw std::invalid_argument("The transaction contains conflicting or unsupported project paths.");
                    }
                }
            }

        std::vector <FileEdit> read_journal(fs::path const & root, fs::path const & journal)
            {
            std::istringstream contents(read_text(journal));
            if (std::string signature; std::getline(contents, signature) . fail() || signature != "tajs_native_transaction 1")
                {
                throw std::runtime_error("Invalid native project transaction journal.");
                }
            std::vector <FileEdit> edits;
            std::string            line;
            while (std::getline(contents, line))
                {
                std::istringstream fields(line);
                std::string        previous, destination;
                if (contents . eof() || (fields >> std::quoted(previous) >> std::quoted(destination)) . fail() ||
                    (previous . empty() && destination . empty()) || !(fields >> std::ws) . eof())
                    {
                    throw std::runtime_error("Invalid native project transaction operation.");
                    }
                edits . push_back(
                                  {
                                  .previous    = previous . empty() ? fs::path{} : project_path(root, utf8_path(previous)),
                                  .destination = destination . empty() ? fs::path{} : project_path(root, utf8_path(destination)),
                                  .contents    = {}
                                  }
                                 );
                }
            if (!contents . eof() || contents . bad() || edits . empty())
                {
                throw std::runtime_error("Incomplete native project transaction journal.");
                }
            check_edits(edits);
            return edits;
            }

        bool transaction_payload(std::wstring_view name)
            {
            // write_atomic_file may leave a PID/sequence temporary file if the process is interrupted.
            if (name . starts_with(L"journal.") || name . starts_with(L"committed."))
                {
                return name . ends_with(L".tmp");
                }
            if (!name . starts_with(L"old-") && !name . starts_with(L"new-"))
                {
                return false;
                }
            name . remove_prefix(4U);
            auto const suffix = name . find(L'.');
            auto const index  = name . substr(0U, suffix);
            return !index . empty() && index . find_first_not_of(L"0123456789") == std::wstring_view::npos &&
                   (suffix == std::wstring_view::npos || name . ends_with(L".tmp"));
            }

        void recover_transaction(fs::path const & root)
            {
            auto const directory = root / transaction_directory;
            if (!present(directory))
                {
                return;
                }
            check_project_path_components(root, transaction_directory);
            auto const journal     = directory / L"journal";
            auto const committed   = directory / L"committed";
            bool const uncommitted = !present(committed);
            std::unordered_set <fs::path> backups;
            for (auto const & entry : fs::directory_iterator(directory))
                {
                DWORD const attributes = file_attributes(entry . path());
                auto const  name       = entry . path() . filename() . native();
                if ((attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0U ||
                    (name != L"journal" && name != L"committed" && !transaction_payload(name)))
                    {
                    throw std::runtime_error("Unexpected file in the native project recovery directory: " + path_text(entry . path()));
                    }
                if (uncommitted && name . starts_with(L"old-") && !name . ends_with(L".tmp"))
                    {
                    static_cast <void>(backups . insert(entry . path()));
                    }
                }
            if (uncommitted)
                {
                auto const edits = present(journal) ? read_journal(root, journal) : std::vector <FileEdit>{};
                for (std::size_t index = 0U; index < edits . size() && !backups . empty(); ++index)
                    {
                    if (!edits[index] . previous . empty())
                        {
                        static_cast <void>(backups . erase(staged_path(directory, L"old-", index)));
                        }
                    }
                if (!backups . empty())
                    {
                    throw std::runtime_error("A native project transaction backup has no journal operation.");
                    }
                for (auto remaining = edits . size(); remaining != 0U; --remaining)
                    {
                    auto const   index  = remaining - 1U;
                    auto const & edit   = edits[index];
                    if (auto const backup = staged_path(directory, L"old-", index); edit . previous . empty() || present(backup))
                        {
                        if (!edit . destination . empty() && !present(staged_path(directory, L"new-", index)))
                            {
                            static_cast <void>(fs::remove(edit . destination));
                            }
                        if (!edit . previous . empty())
                            {
                            move_file(backup, edit . previous);
                            }
                        }
                    }
                }
            // After rollback there are no backups left to restore. For a committed transaction,
            // keep the commit marker until all backups are gone in case cleanup is interrupted.
            static_cast <void>(fs::remove(journal));
            for (auto const & entry : fs::directory_iterator(directory))
                {
                if (entry . path() != committed)
                    {
                    static_cast <void>(fs::remove(entry . path()));
                    }
                }
            static_cast <void>(fs::remove(committed));
            static_cast <void>(fs::remove(directory));
            }

        void publish_files(fs::path const & root, std::span <FileEdit const> edits)
            {
            if (edits . empty())
                {
                return;
                }
            check_edits(edits);
            for (auto const & edit : edits)
                {
                if (!edit . destination . empty() && !same_path(edit . destination, edit . previous) && present(edit . destination))
                    {
                    throw std::runtime_error("The project destination already exists: " + path_text(edit . destination));
                    }
                }
            auto const directory = root / transaction_directory;
            if (!fs::create_directory(directory))
                {
                throw std::runtime_error("Could not create the native project recovery directory.");
                }
            try
                {
                std::ostringstream journal;
                journal . exceptions(std::ios::badbit | std::ios::failbit);
                journal << "tajs_native_transaction 1\n";
                for (std::size_t index = 0U; index < edits . size(); ++index)
                    {
                    auto const & edit        = edits[index];
                    auto const   previous    = edit . previous . empty() ? fs::path{} : *relative_to(edit . previous, root);
                    auto const   destination = edit . destination . empty() ? fs::path{} : *relative_to(edit . destination, root);
                    journal << std::quoted(path_text(previous)) << ' ' << std::quoted(path_text(destination)) << '\n';
                    if (!edit . destination . empty())
                        {
                        write_text(staged_path(directory, L"new-", index), edit . contents);
                        }
                    }
                write_text(directory / L"journal", journal . str());
                for (std::size_t index = 0U; index < edits . size(); ++index)
                    {
                    auto const & edit = edits[index];
                    if (!edit . previous . empty())
                        {
                        move_file(edit . previous, staged_path(directory, L"old-", index));
                        }
                    if (!edit . destination . empty())
                        {
                        static_cast <void>(fs::create_directories(edit . destination . parent_path()));
                        move_file(staged_path(directory, L"new-", index), edit . destination);
                        }
                    }
                write_text(directory / L"committed", "committed\n");
                }
            catch (...)
                {
                recover_transaction(root);
                throw;
                }
            try
                {
                recover_transaction(root);
                }
            catch (std::exception const & error)
                {
                core::log_format(core::LogLevel::Warning, "assets", "Could not clear a committed project transaction: {}", error . what());
                }
            }

        std::uint64_t next_revision(std::uint64_t const revision)
            {
            if (revision == std::numeric_limits <std::uint64_t>::max())
                {
                throw std::overflow_error("Asset revision exhausted.");
                }
            return revision + 1U;
            }
        } // namespace

    NativeAssetStore::NativeAssetStore(fs::path const & project_root, std::vector <fs::path> const & content_roots)
        {
        if (project_root . empty())
            {
            throw std::invalid_argument("A native asset store needs a project directory.");
            }
        root_ = fs::weakly_canonical(fs::absolute(project_root)) . lexically_normal() . make_preferred();
        if (!root_ . has_filename() && root_ != root_ . root_path())
            {
            root_ = root_ . parent_path();
            }
        for (auto const & requested : content_roots)
            {
            auto root = project_path(root_, requested, true);
            if (std::ranges::any_of(
                                    content_roots_,
                                    [&](auto const & other)
                                        {
                                        return relative_to(root, other) . has_value() || relative_to(other, root) . has_value();
                                        }
                                   ))
                {
                throw std::invalid_argument("Project content roots must not overlap.");
                }
            content_roots_ . push_back(std::move(root));
            }
        rebuild();
        }

    void NativeAssetStore::rebuild()
        {
        ProjectLock const lock(root_);
        recover_transaction(root_);
        scan();
        opened_fingerprints_ . clear();
        for (auto const & entry : entries_)
            {
            opened_fingerprints_[entry . metadata . id] = opened_manifest_fingerprint(
                                                                                      fingerprints_ . at(entry . metadata . id),
                                                                                      entry . path
                                                                                     );
            }
        }

    void NativeAssetStore::with_read_lock(std::function <void()> const & read) const
        {
        ProjectLock const lock(root_);
        recover_transaction(root_);
        read();
        }

    void NativeAssetStore::scan()
        {
        std::vector <NativeAssetEntry>                         entries;
        std::unordered_map <AssetId, std::size_t, AssetIdHash> fingerprints;
        for (auto const & root : content_roots_)
            {
            static_cast <void>(project_path(root_, root, true));
            if (!present(root))
                {
                continue;
                }
            for (auto walk = fs::recursive_directory_iterator(root); walk != fs::recursive_directory_iterator{}; ++walk)
                {
                auto const & path       = walk -> path();
                auto const   attributes = file_attributes(path);
                if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0U ||
                    same_path(path, root_ / native_bulk_directory_name) || same_path(path, root_ / transaction_directory))
                    {
                    walk . disable_recursion_pending();
                    continue;
                    }
                if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0U || !same_path(path . extension(), L".tasset"))
                    {
                    continue;
                    }
                try
                    {
                    auto const manifest = read_text(path);
                    auto       metadata = inspect_native_asset(manifest);
                    static_cast <void>(fingerprints . emplace(metadata . id, std::hash <std::string_view>{}(manifest)));
                    if (!metadata . source . empty() && metadata . source . is_relative())
                        {
                        metadata . source = (root_ / metadata . source) . lexically_normal();
                        }
                    entries . push_back({.metadata = std::move(metadata), .path = path});
                    }
                catch (std::exception const & error)
                    {
                    throw std::runtime_error("Invalid native asset " + path_text(path) + ": " + error . what());
                    }
                }
            }
        std::ranges::sort(entries, PathLess{}, &NativeAssetEntry::path);
        std::unordered_map <AssetId, std::size_t, AssetIdHash>           indices;
        std::unordered_map <AssetId, std::vector <AssetId>, AssetIdHash> incoming;
        for (std::size_t i = 0U; i < entries . size(); ++i)
            {
            auto const & entry             = entries[i];
            if (auto const [position, added] = indices . emplace(entry . metadata . id, i); !added)
                {
                throw std::runtime_error(
                                         std::format(
                                                     "Duplicate asset ID {} in {} and {}",
                                                     asset_id_string(entry . metadata . id),
                                                     path_text(entries[position -> second] . path),
                                                     path_text(entry . path)
                                                    )
                                        );
                }
            for (auto const dependency : entry . metadata . dependencies)
                {
                incoming[dependency] . push_back(entry . metadata . id);
                }
            }
        entries_      = std::move(entries);
        indices_      = std::move(indices);
        incoming_     = std::move(incoming);
        fingerprints_ = std::move(fingerprints);
        }

    fs::path NativeAssetStore::asset_path(fs::path const & path) const
        {
        auto full = project_path(root_, path);
        if (!same_path(full . extension(), L".tasset") ||
            std::ranges::none_of(
                                 content_roots_,
                                 [&](auto const & root)
                                     {
                                     auto const relative = relative_to(full, root);
                                     return relative && !relative -> empty();
                                     }
                                ))
            {
            throw std::invalid_argument("An asset needs a .tasset path inside a project content root: " + path_text(path));
            }
        return full;
        }

    fs::path NativeAssetStore::folder_for(fs::path const & asset) const
        {
        if (auto const relative = relative_to(asset . parent_path(), content_roots_ . front()))
            {
            return *relative;
            }
        return *relative_to(asset . parent_path(), root_);
        }

    NativeAssetEntry const * NativeAssetStore::find(AssetId const id) const
        {
        auto const found = indices_ . find(id);
        return found == indices_ . end() ? nullptr : &entries_[found -> second];
        }

    NativeAssetEntry const & NativeAssetStore::require(AssetId const id) const
        {
        if (auto const * entry = find(id))
            {
            return *entry;
            }
        throw std::invalid_argument("No native asset has ID " + asset_id_string(id));
        }

    NativeAssetEntry const & NativeAssetStore::require(AssetId const id, std::uint64_t expected_revision) const
        {
        auto const & entry = require(id);
        if (entry . metadata . revision != expected_revision)
            {
            throw std::runtime_error(
                                     std::format(
                                                 "The native asset revision changed from {} to {}: {}",
                                                 expected_revision,
                                                 entry . metadata . revision,
                                                 path_text(entry . path)
                                                )
                                    );
            }
        return entry;
        }

    std::string NativeAssetStore::read_current_manifest(NativeAssetEntry const & entry) const
        {
        auto manifest = read_text(asset_path(entry . path));
        if (std::hash <std::string_view>{}(manifest) != fingerprints_ . at(entry . metadata . id))
            {
            throw std::runtime_error(
                                     std::format(
                                                 "The native asset file changed since revision {} was opened: {}",
                                                 entry . metadata . revision,
                                                 path_text(entry . path)
                                                )
                                    );
            }
        return manifest;
        }

    void NativeAssetStore::check_unchanged(AssetId const id, std::uint64_t const expected_revision) const
        {
        auto const & entry = require(id, expected_revision);
        if (auto const opened = opened_fingerprints_ . find(id); opened == opened_fingerprints_ . end() ||
            opened -> second != opened_manifest_fingerprint(fingerprints_ . at(id), entry . path))
            {
            throw std::runtime_error("The native asset changed since it was opened. Reload it before editing: " + path_text(entry . path));
            }
        static_cast <void>(read_current_manifest(entry));
        }

    AssetRecord NativeAssetStore::decode_entry(NativeAssetEntry const & entry) const
        {
        auto record = decode_native_asset(read_current_manifest(entry), root_);
        if (record . id != entry . metadata . id || record . revision != entry . metadata . revision ||
            record . kind() != entry . metadata . kind || record . name != entry . metadata . name ||
            record . dependencies() != entry . metadata . dependencies)
            {
            throw std::runtime_error("The native asset changed on disk. Rebuild the registry: " + path_text(entry . path));
            }
        record . folder = folder_for(entry . path);
        return record;
        }

    AssetRecord NativeAssetStore::load(AssetId const id) const
        {
        ProjectLock const lock(root_);
        recover_transaction(root_);
        return decode_entry(require(id));
        }

    AssetRecord NativeAssetStore::defer_entry(NativeAssetEntry const & entry) const
        {
        auto const & metadata     = entry . metadata;
        // Capture the descriptor revision so undo snapshots survive later saves and moves.
        auto         load_payload = [manifest = read_current_manifest(entry), root = root_, path = entry . path]
            {
            try
                {
                return decode_native_asset(manifest, root) . payload;
                }
            catch (std::exception const & error)
                {
                throw std::runtime_error("Could not load " + path_text(path) + ": " + error . what());
                }
            };
        return {
                .id               = metadata . id,
                .name             = metadata . name,
                .folder           = folder_for(entry . path),
                .source           = metadata . source,
                .source_key       = metadata . source_key,
                .revision         = metadata . revision,
                .payload          = {},
                .deferred_payload = std::make_shared <DeferredAssetPayload>(
                                                                            metadata . kind,
                                                                            metadata . dependencies,
                                                                            metadata . composition_role,
                                                                            std::move(load_payload)
                                                                           ),
                .import_provenance = metadata . import_provenance,
                };
        }

    AssetDatabase NativeAssetStore::load_catalog() const
        {
        std::vector <AssetRecord> records;
        with_read_lock(
                       [&]
                           {
                           records . reserve(entries_ . size());
                           for (auto const & entry : entries_)
                               {
                               records . push_back(defer_entry(entry));
                               }
                           }
                      );
        return AssetDatabase::from_records(records);
        }

    std::vector <AssetRecord> NativeAssetStore::load_closure(std::span <AssetId const> roots) const
        {
        ProjectLock const lock(root_);
        recover_transaction(root_);
        std::vector <AssetRecord>                 records;
        std::vector <AssetId>                     pending(roots . begin(), roots . end());
        std::unordered_set <AssetId, AssetIdHash> visited;
        for (std::size_t i = 0U; i < pending . size(); ++i)
            {
            auto const id = pending[i];
            if (!id || !visited . insert(id) . second)
                {
                continue;
                }
            auto const & entry = require(id);
            records . push_back(defer_entry(entry));
            static_cast <void>(pending . insert(pending . end(), entry . metadata . dependencies . begin(), entry . metadata . dependencies . end()));
            }
        return records;
        }

    std::vector <AssetId> NativeAssetStore::references_to(AssetId const id) const
        {
        auto const found = incoming_ . find(id);
        return found == incoming_ . end() ? std::vector <AssetId>{} : found -> second;
        }

    fs::path NativeAssetStore::edited_path(AssetId const id, std::string_view const name, fs::path const & folder) const
        {
        auto const & entry    = require(id);
        auto const   filename = name == entry . metadata . name ? entry . path . filename() : asset_filename(name);
        if (folder == folder_for(entry . path))
            {
            return asset_path(entry . path . parent_path() / filename);
            }
        if (folder . has_root_path())
            {
            throw std::invalid_argument("Asset folders must be relative to a content root.");
            }
        for (auto root = std::next(content_roots_ . begin()); root != content_roots_ . end(); ++root)
            {
            if (relative_to(folder, *relative_to(*root, root_)))
                {
                return asset_path(root_ / folder / filename);
                }
            }
        auto const owner = std::ranges::find_if(
                                                content_roots_,
                                                [&](auto const & root)
                                                    {
                                                    return relative_to(entry . path, root) . has_value();
                                                    }
                                               );
        auto const path = asset_path(*owner / folder / filename);
        if (!relative_to(path, *owner) . has_value())
            {
            throw std::invalid_argument("The asset folder is outside its content root.");
            }
        return path;
        }

    void NativeAssetStore::write(
            std::span <NativeAssetWrite const>                      assets,
            std::span <NativeDocumentWrite const>                   documents,
            std::span <NativeAssetDelete const>                     deletions,
            std::function <void(AssetId)> const &                   check_external_references,
            std::function <void(AssetId, std::string_view)> const & check_external_slots
            )
        {
        if (assets . empty() && documents . empty() && deletions . empty())
            {
            return;
            }
        ProjectLock const lock(root_);
        recover_transaction(root_);
        for (auto const & edit : assets)
            {
            if (edit . expected_revision)
                {
                check_unchanged(edit . record . id, *edit . expected_revision);
                }
            }
        for (auto const & edit : deletions)
            {
            check_unchanged(edit . id, edit . expected_revision);
            }
        scan();
        write_locked(assets, documents, deletions, check_external_references, check_external_slots);
        }

    void NativeAssetStore::write_locked(
            std::span <NativeAssetWrite const>                      assets,
            std::span <NativeDocumentWrite const>                   documents,
            std::span <NativeAssetDelete const>                     deletions,
            std::function <void(AssetId)> const &                   check_external_references,
            std::function <void(AssetId, std::string_view)> const & check_external_slots
            )
        {
        std::unordered_set <AssetId, AssetIdHash> removed;
        for (auto const & edit : deletions)
            {
            if (!removed . insert(edit . id) . second)
                {
                throw std::invalid_argument("An asset can only be deleted once per transaction.");
                }
            }

        std::vector <AssetRecord>                              staged;
        std::unordered_map <AssetId, std::size_t, AssetIdHash> pending;
        std::vector <FileEdit>                                 files;
        std::vector <AssetId>                                  validate;
        for (auto const & edit : assets)
            {
            auto record = edit . record;
            if (!record . id || record . revision == 0U || !record . has_payload())
                {
                throw std::invalid_argument("A .tasset write requires a reusable asset, identity, and revision.");
                }
            if (removed . contains(record . id))
                {
                throw std::invalid_argument("An asset cannot be updated and deleted in the same transaction.");
                }
            auto const * original = edit . expected_revision ? &require(record . id, *edit . expected_revision) : nullptr;
            if (original != nullptr)
                {
                if (record . revision <= original -> metadata . revision || record . kind() != original -> metadata . kind)
                    {
                    throw std::invalid_argument("Asset updates must keep their type and advance their revision.");
                    }
                }
            else if (find(record . id) != nullptr)
                {
                throw std::invalid_argument("This asset ID already exists: " + asset_id_string(record . id));
                }

            auto destination = edit . path;
            if (destination . empty())
                {
                if (original != nullptr)
                    {
                    destination = original -> path;
                    }
                else
                    {
                    if (content_roots_ . empty())
                        {
                        throw std::invalid_argument("This project has no content root.");
                        }
                    if (record . folder . has_root_path())
                        {
                        throw std::invalid_argument("Asset folders must be relative to a content root.");
                        }
                    destination = content_roots_ . front() / record . folder / asset_filename(record . name);
                    if (auto const within = relative_to(destination . lexically_normal() . make_preferred(), content_roots_ . front());
                        !within . has_value() || within -> empty())
                        {
                        throw std::invalid_argument("The asset folder is outside its content root.");
                        }
                    }
                }
            destination     = asset_path(destination);
            record . folder = folder_for(destination);
            if (record . is_deferred())
                {
                record . payload = record . payload_data();
                record . deferred_payload . reset();
                }
            if (!pending . emplace(record . id, staged . size()) . second)
                {
                throw std::invalid_argument("The transaction contains more than one write for the same asset.");
                }
            validate . push_back(record . id);
            if (auto const * texture = record . get <Texture2DAsset>(); texture != nullptr && texture -> compression == TextureCompression::BC5)
                {
                for (auto const id : references_to(record . id))
                    {
                    if (auto const kind = require(id) . metadata . kind;
                        !removed . contains(id) && (kind == AssetKind::Material || kind == AssetKind::MaterialInstance))
                        {
                        validate . push_back(id);
                        }
                    }
                }
            staged . push_back(std::move(record));
            files . push_back(
                              {.previous = original != nullptr ? original -> path : fs::path{}, .destination = std::move(destination), .contents = {}}
                             );
            }

        auto const has_slot = [&](AssetId const mesh, std::string_view const slot)
            {
            if (auto const edit = pending . find(mesh); edit != pending . end())
                {
                auto const * record = staged[edit -> second] . get <StaticMeshAsset>();
                return record != nullptr && std::ranges::contains(record -> slots, slot, &MaterialSlot::identifier);
                }
            auto const * entry = find(mesh);
            return entry != nullptr && !removed . contains(mesh) && std::ranges::contains(entry -> metadata . mesh_slots, slot);
            };
        auto const reject_slot_use = [](scene::MeshSlotReference const & reference, fs::path const & path)
            {
            throw std::invalid_argument(
                                        std::format(
                                                    "Material slot '{}' on mesh {} is missing for entity {} in {}.",
                                                    reference . slot,
                                                    asset_id_string(reference . mesh),
                                                    reference . entity,
                                                    path_text(path)
                                                   )
                                       );
            };
        auto const check_slots = [&](std::span <scene::MeshSlotReference const> references, fs::path const & path)
            {
            for (auto const & reference : references)
                {
                if (!has_slot(reference . mesh, reference . slot))
                    {
                    reject_slot_use(reference, path);
                    }
                auto const   edit  = pending . find(reference . material);
                auto const * entry = find(reference . material);
                auto const   kind  = edit != pending . end() ?
                                         std::optional(staged[edit -> second] . kind()) :
                                         entry != nullptr && !removed . contains(reference . material) ?
                                             std::optional(entry -> metadata . kind) :
                                             std::nullopt;
                if (kind != AssetKind::Material && kind != AssetKind::MaterialInstance)
                    {
                    throw std::invalid_argument(
                                                std::format(
                                                            "Material slot '{}' for entity {} in {} needs a Material or Material Instance.",
                                                            reference . slot,
                                                            reference . entity,
                                                            path_text(path)
                                                           )
                                               );
                    }
                }
            };
        for (std::size_t i = 0U; i < staged . size(); ++i)
            {
            auto const & record = staged[i];
            if (auto const * composition = record . get <CompositionAsset>())
                {
                auto const graph = scene::inspect_native_graph_references(composition -> graph);
                check_slots(graph . mesh_slots, files[i] . destination);
                }
            auto const * original = find(record . id);
            if (original == nullptr || record . kind() != AssetKind::StaticMesh)
                {
                continue;
                }
            for (auto const & slot : original -> metadata . mesh_slots)
                {
                if (has_slot(record . id, slot))
                    {
                    continue;
                    }
                for (auto const referrer : references_to(record . id))
                    {
                    if (pending . contains(referrer) || removed . contains(referrer))
                        {
                        continue;
                        }
                    auto const & entry = require(referrer);
                    for (auto const & reference : entry . metadata . slot_references)
                        {
                        if (reference . mesh == record . id && reference . slot == slot)
                            {
                            reject_slot_use(reference, entry . path);
                            }
                        }
                    }
                if (check_external_slots)
                    {
                    check_external_slots(record . id, slot);
                    }
                }
            }

        for (auto const & document : documents)
            {
            auto const path   = project_path(root_, document . path);
            auto const suffix = path . extension();
            if (!same_path(suffix, L".tlevel") && !same_path(suffix, L".tproject"))
                {
                throw std::invalid_argument("A native document write requires a .tlevel or .tproject path.");
                }
            if (document . expected_contents . has_value() != present(path) ||
                (document . expected_contents && read_text(path) != *document . expected_contents))
                {
                throw std::runtime_error("The project document changed since editing began: " + path_text(path));
                }
            if (same_path(suffix, L".tlevel"))
                {
                auto const level = scene::inspect_native_level(document . contents);
                for (auto const dependency : level . dependencies)
                    {
                    if (removed . contains(dependency))
                        {
                        throw std::invalid_argument("The staged project document still references a deleted asset: " + path_text(path));
                        }
                    if (!pending . contains(dependency))
                        {
                        static_cast <void>(require(dependency));
                        }
                    }
                check_slots(level . mesh_slots, path);
                }
            files . push_back(
                              {
                              .previous    = document . expected_contents ? path : fs::path{},
                              .destination = path,
                              .contents    = document . contents
                              }
                             );
            }

        for (auto const & edit : deletions)
            {
            auto const & entry = require(edit . id, edit . expected_revision);
            for (auto const referrer : references_to(edit . id))
                {
                if (!removed . contains(referrer) && !pending . contains(referrer))
                    {
                    throw std::invalid_argument(
                                                std::format(
                                                            "Asset {} still has an asset reference from {}.",
                                                            asset_id_string(edit . id),
                                                            asset_id_string(referrer)
                                                           )
                                               );
                    }
                }
            if (check_external_references)
                {
                check_external_references(edit . id);
                }
            files . push_back({.previous = entry . path, .destination = {}, .contents = {}});
            }
        check_edits(files);

        // Validate only the assets this operation changes and their relevant dependency graph.
        std::vector <AssetRecord>                 records;
        std::unordered_set <AssetId, AssetIdHash> visited;
        for (std::size_t i = 0U; i < validate . size(); ++i)
            {
            auto const id = validate[i];
            if (!visited . insert(id) . second)
                {
                continue;
                }
            if (removed . contains(id))
                {
                throw std::invalid_argument(
                                            "An asset in the staged dependency graph still references a deleted asset: " +
                                            asset_id_string(id)
                                           );
                }
            auto const edit = pending . find(id);
            records . push_back(edit == pending . end() ? decode_entry(require(id)) : staged[edit -> second]);
            auto const dependencies = records . back() . dependencies();
            static_cast <void>(validate . insert(validate . end(), dependencies . begin(), dependencies . end()));
            }
        static_cast <void>(AssetDatabase::from_records(records));

        static_cast <void>(fs::create_directories(root_));
        // The codec writes immutable, content-addressed bulk before its referring descriptor.
        for (std::size_t i = 0U; i < staged . size(); ++i)
            {
            files[i] . contents = encode_native_asset(staged[i], root_);
            }
        publish_files(root_, files);
        scan();
        for (auto const & record : staged)
            {
            opened_fingerprints_[record . id] = opened_manifest_fingerprint(fingerprints_ . at(record . id), require(record . id) . path);
            }
        for (auto const & edit : deletions)
            {
            static_cast <void>(opened_fingerprints_ . erase(edit . id));
            }
        }

    void NativeAssetStore::rename(AssetId const id, std::uint64_t expected_revision, std::string name)
        {
        ProjectLock const lock(root_);
        recover_transaction(root_);
        check_unchanged(id, expected_revision);
        scan();
        auto const & entry = require(id, expected_revision);
        if (entry . metadata . name == name)
            {
            return;
            }
        auto record                 = decode_entry(entry);
        record . name               = std::move(name);
        record . revision           = next_revision(expected_revision);
        auto const             path = entry . path . parent_path() / asset_filename(record . name);
        NativeAssetWrite const edit{.record = std::move(record), .expected_revision = expected_revision, .path = path};
        write_locked(std::span(&edit, 1U), {});
        }

    void NativeAssetStore::move(AssetId const id, std::uint64_t expected_revision, fs::path const & destination_folder)
        {
        ProjectLock const lock(root_);
        recover_transaction(root_);
        check_unchanged(id, expected_revision);
        scan();
        auto const & entry  = require(id, expected_revision);
        auto const   folder = destination_folder . empty() ? content_roots_ . front() : destination_folder;
        auto const   path   = asset_path(folder / entry . path . filename());
        if (path . native() == entry . path . native())
            {
            return;
            }
        auto record       = decode_entry(entry);
        record . revision = next_revision(expected_revision);
        NativeAssetWrite const edit{.record = std::move(record), .expected_revision = expected_revision, .path = path};
        write_locked(std::span(&edit, 1U), {});
        }

    AssetId NativeAssetStore::duplicate(AssetId const id, std::uint64_t const expected_revision, std::string name)
        {
        ProjectLock const lock(root_);
        recover_transaction(root_);
        check_unchanged(id, expected_revision);
        scan();
        auto const & entry  = require(id, expected_revision);
        auto         record = decode_entry(entry);
        record . id         = new_asset_id();
        record . name       = std::move(name);
        record . source . clear();
        record . source_key . clear();
        record . import_provenance . reset();
        record . revision           = 1U;
        auto const             copy = record . id;
        auto const             path = entry . path . parent_path() / asset_filename(record . name);
        NativeAssetWrite const edit{.record = std::move(record), .expected_revision = std::nullopt, .path = path};
        write_locked(std::span(&edit, 1U), {});
        return copy;
        }

    void NativeAssetStore::erase(
            AssetId const                         id,
            std::uint64_t const                   expected_revision,
            std::function <void(AssetId)> const & check_external_references
            )
        {
        NativeAssetDelete const edit{.id = id, .expected_revision = expected_revision};
        write({}, {}, std::span(&edit, 1U), check_external_references);
        }
    } // namespace tajs::assets
