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

void EditorProject::replace(scene::ProjectAuthoringSession next) {
    session_ = std::move(next);
    ++generation_;
}

EditorProject::Opened EditorProject::open(fs::path const& source) {
    TAJS_PROFILE_SCOPE_CATEGORY("Project open", diagnostics::Category::Startup);
    auto const descriptor = project_for(source);
    if (!descriptor) {
        throw std::runtime_error("The Scene must be inside its native project.");
    }
    bool const project_file = scene::is_native_project(source);
    auto const level_path = [&](scene::NativeProject const& project) {
        return project_file ? project.find_startup_scene() : std::optional(source);
    };
    if (session_.project() && session_.project()->path() == *descriptor) {
        auto const path = level_path(*session_.project());
        return {path ? session_.open_scene(*path) : assets::AssetId{}, false, project_file,
                !path && static_cast<bool>(session_.project()->descriptor().startup_scene)};
    }
    auto                           catalog = std::make_shared<assets::AssetDatabase>();
    auto                           project = std::make_unique<scene::NativeProject>(*descriptor, catalog.get());
    auto const                     path = level_path(*project);
    scene::ProjectAuthoringSession next;
    next.reset(std::move(project), std::move(catalog));
    auto const level = path ? next.open_scene(*path) : assets::AssetId{};
    replace(std::move(next));
    return {level, true, project_file, !path && static_cast<bool>(session_.project()->descriptor().startup_scene)};
}

assets::AssetId EditorProject::load_scene(assets::AssetId id) {
    TAJS_PROFILE_SCOPE_CATEGORY("Scene open", diagnostics::Category::Startup);
    if (auto const* opened = session_.find_scene(id); opened && opened->document) {
        return id;
    }
    throw std::invalid_argument("The Scene is no longer in the project.");
}

assets::AssetId EditorProject::create_scene(fs::path const& folder) {
    std::wstring name = L"Untitled";
    fs::path     destination;
    if (auto const* project = session_.project()) {
        auto const directory = !folder.empty()
                                   ? project->checked_content_path(folder)
                                   : project->path().parent_path() / project->descriptor().layout.content_roots.front() / L"Scenes";
        if (!folder.empty() && !fs::is_directory(directory)) {
            throw std::invalid_argument("Choose an existing Content folder for the new Scene.");
        }
        auto const extension = L".tscene";
        destination = directory / (name + extension);
        for (unsigned suffix = 2U; fs::exists(destination) || std::ranges::contains(scenes_, destination, &assets::NativeAssetEntry::path);
             ++suffix) {
            name = std::format(L"Untitled {}", suffix);
            destination = directory / (name + extension);
        }
        return session_.add_scene({}, utf8(name), std::move(destination));
    }
    auto const records = session_.database()->records();
    for (unsigned suffix = 2U; std::ranges::any_of(
             records, [&](auto const& record) { return record.kind() == assets::AssetKind::Scene && record.name == utf8(name); });
         ++suffix) {
        name = std::format(L"Untitled {}", suffix);
    }
    return session_.add_scene({}, utf8(name));
}

assets::AssetId EditorProject::save_as_project(fs::path const& destination, assets::AssetId startup) {
    TAJS_PROFILE_SCOPE_CATEGORY("Save project", diagnostics::Category::Editor);
    auto const saved = session_.publish_new_project(destination, utf8(destination.stem().wstring()), startup);
    ++generation_;
    return saved;
}

void EditorProject::refresh_scenes() {
    std::vector<assets::NativeAssetEntry> next;
    for (auto const& record : session_.database()->records()) {
        if (record.kind() != assets::AssetKind::Scene)
            continue;
        auto const*              saved = session_.project() ? session_.project()->asset_store().find(record.id) : nullptr;
        assets::NativeAssetEntry entry{};
        entry.metadata.id = record.id;
        entry.metadata.kind = record.kind();
        entry.metadata.name = record.name;
        entry.metadata.revision = saved ? saved->metadata.revision : 0;
        entry.path = saved ? saved->path : session_.find_scene(record.id)->path;
        next.push_back(std::move(entry));
    }
    std::ranges::sort(next, {}, &assets::NativeAssetEntry::path);
    scenes_ = std::move(next);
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
