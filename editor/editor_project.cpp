#include "engine/core/diagnostics/diagnostics.h"

#include "editor/editor_project.h"

#include "editor/scene_tools.h"
#include "engine/scene/render_world.h"

#include <algorithm>
#include <format>
#include <stdexcept>

namespace tajs::editor {
namespace fs = std::filesystem;
namespace {
std::optional<fs::path> project_for(fs::path const& source) {
    return scene::is_native_project(source) ? std::optional(source) : scene::find_native_project(source);
}
}

bool EditorProject::owns(fs::path const& source) const { return session_.project() && project_for(source) == session_.project()->path(); }

std::vector<scene::ProjectLevelDraft> EditorProject::reference_drafts() const {
    std::vector<scene::ProjectLevelDraft> drafts;
    for (auto const& [id, level] : session_.levels()) {
        if (level.document) {
            drafts.push_back({.id = id, .name = level.name, .path = level.path, .document = level.document.get()});
        }
    }
    return drafts;
}

void EditorProject::replace(scene::ProjectAuthoringSession next) {
    session_ = std::move(next);
    ++generation_;
}

EditorProject::Opened EditorProject::open(fs::path const& source) {
    TAJS_PROFILE_SCOPE_CATEGORY("Project open", diagnostics::Category::Startup);
    auto const descriptor = project_for(source);
    if (!descriptor) {
        throw std::runtime_error("The Level must be inside its native project.");
    }
    bool const project_file = scene::is_native_project(source);
    auto const level_path = [&](scene::NativeProject const& project) {
        return project_file ? project.find_startup_level() : std::optional(source);
    };
    if (session_.project() && session_.project()->path() == *descriptor) {
        auto const path = level_path(*session_.project());
        return {path ? session_.open_level(*path) : assets::AssetId{}, false, project_file,
                !path && static_cast<bool>(session_.project()->descriptor().startup_level)};
    }
    auto                           project = std::make_unique<scene::NativeProject>(*descriptor);
    auto const                     path = level_path(*project);
    scene::ProjectAuthoringSession next;
    next.reset(std::move(project));
    auto const level = path ? next.open_level(*path) : assets::AssetId{};
    replace(std::move(next));
    return {level, true, project_file, !path && static_cast<bool>(session_.project()->descriptor().startup_level)};
}

assets::AssetId EditorProject::load_level(assets::AssetId id) {
    TAJS_PROFILE_SCOPE_CATEGORY("Level open", diagnostics::Category::Startup);
    if (auto const* opened = session_.find_level(id); opened && opened->document) {
        return id;
    }
    auto const entry = std::ranges::find(levels_, id, [](auto const& level) { return level.metadata.id; });
    if (entry == levels_.end()) {
        throw std::invalid_argument("The Level is no longer in the project.");
    }
    auto snapshot = session_.project()->read_level(entry->path);
    if (snapshot.level.id != id) {
        throw std::invalid_argument("The Level's identity changed on disk. Refresh the project catalog.");
    }
    return session_.open_level(std::move(snapshot));
}

assets::AssetId EditorProject::create_level(fs::path const& folder) {
    std::wstring name = L"Untitled";
    fs::path     destination;
    if (auto const* project = session_.project()) {
        auto const directory = !folder.empty() ? project->checked_content_path(folder)
                               : project->descriptor().scene_format
                                   ? project->path().parent_path() / project->descriptor().layout.content_roots.front() / L"Scenes"
                                   : project->levels_directory();
        if (!folder.empty() && !fs::is_directory(directory)) {
            throw std::invalid_argument("Choose an existing Content folder for the new Level.");
        }
        auto const extension = project->descriptor().scene_format ? L".tscene" : L".tlevel";
        destination = directory / (name + extension);
        for (unsigned suffix = 2U; fs::exists(destination) || std::ranges::contains(levels_, destination, &scene::NativeLevelEntry::path);
             ++suffix) {
            name = std::format(L"Untitled {}", suffix);
            destination = directory / (name + extension);
        }
        return session_.add_level({}, utf8(name), std::move(destination));
    }
    scene::ProjectAuthoringSession next;
    auto const                     id = next.add_level({}, utf8(name));
    replace(std::move(next));
    return id;
}

assets::AssetId EditorProject::save_as_project(fs::path const& destination, assets::AssetId startup) {
    TAJS_PROFILE_SCOPE_CATEGORY("Save project", diagnostics::Category::Editor);
    auto const saved = session_.publish_new_project(destination, utf8(destination.stem().wstring()), startup);
    ++generation_;
    return saved;
}

void EditorProject::refresh_levels() {
    auto next = session_.project() ? session_.project()->levels() : std::vector<scene::NativeLevelEntry>{};
    std::erase_if(next, [&](auto const& entry) {
        auto const* level = session_.find_level(entry.metadata.id);
        return (level && !level->document) || (scene::is_native_scene(entry.path) && !session_.database()->find(entry.metadata.id));
    });
    for (auto const& [id, level] : session_.levels()) {
        if (level.document && !level.saved && !level.path.empty()) {
            next.push_back({.metadata = {.id = id, .name = level.name, .revision = 0}, .path = level.path});
        }
    }
    if (auto const* project = session_.project()) {
        for (auto const& record : session_.database()->records()) {
            if (record.scene_document && !project->asset_store().find(record.id)) {
                next.push_back(
                    {.metadata = {.id = record.id, .name = record.name, .revision = 0}, .path = session_.find_level(record.id)->path});
            }
        }
    }
    std::ranges::sort(next, {}, &scene::NativeLevelEntry::path);
    levels_ = std::move(next);
}

scene::SessionChange EditorProject::refresh() {
    TAJS_PROFILE_SCOPE_CATEGORY("Project refresh", diagnostics::Category::Editor);
    auto edited = session_.refresh();
    if (!edited.documents.empty()) {
        ++generation_;
    }
    return edited;
}
} // namespace tajs::editor
