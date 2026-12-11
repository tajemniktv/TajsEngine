#include "editor/recent_projects.h"

#include "editor/render_preferences.h"
#include "editor/scene_tools.h"
#include "engine/core/document_json.h"
#include "engine/core/log.h"
#include "engine/platform/atomic_file.h"
#include "engine/project/native_project.h"

#include <windows.h>

#include <fstream>
#include <system_error>

namespace tajs::editor {
namespace {
constexpr std::size_t recent_limit = 16;

auto recents_path() { return editor_preferences_path().parent_path() / L"recent-projects.json"; }

bool same_path(std::filesystem::path const& left, std::filesystem::path const& right) {
    return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_EQUAL;
}

std::vector<RecentProject> read_recents(std::filesystem::path const& path) {
    std::vector<RecentProject> result;
    std::ifstream              input(path, std::ios::binary);
    if (!input) {
        if (std::filesystem::exists(path))
            throw std::runtime_error("Could not read recent projects.");
        return result;
    }
    auto const json = document_json::Json::parse(input, nullptr, false);
    if (!json.is_array()) {
        core::log(core::LogLevel::Warning, "editor", "Ignoring an unreadable recent projects list.");
        return result;
    }
    for (auto const& item : json) {
        if (!item.is_object() || !item.contains("path") || !item["path"].is_string() || !item.contains("name") || !item["name"].is_string())
            continue;
        auto source = std::filesystem::path(wide(item["path"].get_ref<std::string const&>()));
        auto name = wide(item["name"].get_ref<std::string const&>());
        if (!source.is_absolute() || !scene::is_native_project(source) || source.native().find(L'\0') != std::wstring::npos ||
            std::ranges::any_of(result, [&](auto const& entry) { return same_path(source, entry.path); }))
            continue;
        result.push_back({std::move(source), std::move(name)});
        if (result.size() == recent_limit)
            break;
    }
    return result;
}

void update_recents(std::filesystem::path const& path, std::wstring const* name) {
    auto const storage = recents_path();
    std::filesystem::create_directories(storage.parent_path());
    // Merge against the latest list when multiple editor processes are open.
    auto const mutex = CreateMutexW(nullptr, FALSE, L"Local\\TajemnikTV.TajsEngine.RecentProjects");
    if (!mutex)
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "Could not lock recent projects");
    struct Lock {
        HANDLE mutex;
        bool   acquired = false;
        ~Lock() {
            if (acquired)
                ReleaseMutex(mutex);
            CloseHandle(mutex);
        }
    } lock{mutex};
    auto const result = WaitForSingleObject(mutex, 250);
    lock.acquired = result == WAIT_OBJECT_0 || result == WAIT_ABANDONED;
    if (!lock.acquired)
        throw std::runtime_error("Recent projects are busy. Try again.");

    auto entries = read_recents(storage);
    std::erase_if(entries, [&](auto const& entry) { return same_path(entry.path, path); });
    if (name)
        entries.insert(entries.begin(), {path, *name});
    if (entries.size() > recent_limit)
        entries.resize(recent_limit);
    auto json = document_json::Json::array();
    for (auto const& entry : entries)
        json.push_back({{"path", utf8(entry.path.native())}, {"name", utf8(entry.name)}});
    platform::write_atomic_file(storage, [&](std::ostream& out) { out << json.dump(2) << '\n'; });
}
} // namespace

std::vector<RecentProject> recent_projects() { return read_recents(recents_path()); }

void remember_project(std::filesystem::path const& path, std::wstring const& name) noexcept {
    try {
        update_recents(path, &name);
    } catch (std::exception const& error) {
        core::log_format(core::LogLevel::Warning, "editor", "Could not remember the project: {}", error.what());
    }
}

void forget_project(std::filesystem::path const& path) { update_recents(path, nullptr); }
} // namespace tajs::editor
