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
    auto const descriptor = project_for(source);
    if (!descriptor) {
        throw std::runtime_error("The Level must be inside its native project.");
    }
    bool const project_file = scene::is_native_project(source);
    if (session_.project() && session_.project()->path() == *descriptor) {
        return {session_.open_level(project_file ? session_.project()->startup_level() : source), false, project_file};
    }
    auto                           project = std::make_unique<scene::NativeProject>(*descriptor);
    auto const                     path = project_file ? project->startup_level() : source;
    scene::ProjectAuthoringSession next;
    next.reset(std::move(project));
    auto const level = next.open_level(path);
    replace(std::move(next));
    return {level, true, project_file};
}

assets::AssetId EditorProject::load_level(assets::AssetId id) {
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

assets::AssetId EditorProject::create_level(assets::AssetId reference) {
    auto const* previous = session_.find_level(reference);
    if (!previous && !session_.project()) {
        auto const available = std::ranges::find_if(session_.levels(), [](auto const& entry) { return entry.second.document != nullptr; });
        if (available != session_.levels().end()) {
            previous = &available->second;
        }
    }
    auto         document = previous && previous->document ? scene::create_default_level(scene::evaluate_scene_camera(*previous->document))
                                                           : scene::create_default_level();
    std::wstring name = L"Untitled";
    fs::path     destination;
    if (auto const* project = session_.project()) {
        auto const directory = project->levels_directory();
        destination = directory / (name + L".tlevel");
        for (unsigned suffix = 2U; fs::exists(destination) || std::ranges::contains(levels_, destination, &scene::NativeLevelEntry::path);
             ++suffix) {
            name = std::format(L"Untitled {}", suffix);
            destination = directory / (name + L".tlevel");
        }
        return session_.add_level(std::move(document), utf8(name), std::move(destination));
    }
    scene::ProjectAuthoringSession next;
    auto const                     id = next.add_level(std::move(document), utf8(name));
    replace(std::move(next));
    return id;
}

assets::AssetId EditorProject::save_as_project(fs::path const& destination, assets::AssetId startup) {
    if (!startup) {
        auto const available = std::ranges::find_if(session_.levels(), [](auto const& entry) { return entry.second.document != nullptr; });
        startup = available == session_.levels().end() ? assets::new_asset_id() : available->first;
    }
    auto const* level = session_.find_level(startup);
    auto        document = level && level->document ? *level->document : scene::create_default_level();
    scene::create_native_project(destination, utf8(destination.stem().wstring()),
                                 {.id = startup, .name = "Main", .document = std::move(document)}, *session_.database());
    return open(destination).level;
}

void EditorProject::refresh_levels() {
    auto next = session_.project() ? session_.project()->levels() : std::vector<scene::NativeLevelEntry>{};
    for (auto const& [id, level] : session_.levels()) {
        if (level.document && !level.saved && !level.path.empty()) {
            next.push_back({.metadata = {.id = id, .name = level.name, .revision = 0}, .path = level.path});
        }
    }
    std::ranges::sort(next, {}, &scene::NativeLevelEntry::path);
    levels_ = std::move(next);
}

scene::SessionChange EditorProject::refresh() {
    auto edited = session_.refresh();
    if (!edited.documents.empty()) {
        ++generation_;
    }
    return edited;
}
} // namespace tajs::editor
