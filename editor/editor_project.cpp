#include "engine/core/diagnostics/diagnostics.h"

#include "editor/editor_project.h"
#include "engine/core/log.h"
#include "engine/core/tasks.h"
#include "editor/content_browser.h"

#include "editor/scene_tools.h"
#include "engine/scene/render_world.h"

#include <algorithm>
#include <format>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

namespace tajs::editor {
namespace fs = std::filesystem;
namespace {
std::optional<fs::path> project_for(fs::path const& source) {
    return scene::is_native_project(source) ? std::optional(source) : scene::find_native_project(source);
}

using DraftRoots = std::unordered_map<fs::path, fs::path>;

ContentAssetPath content_path(scene::ProjectAuthoringSession const& session, assets::AssetRecord const& record, DraftRoots& roots) {
    auto const& store = session.project()->asset_store();
    if (store.find(record.id)) {
        auto const path = store.catalog_path(record);
        return {record.id, path};
    }
    if (record.kind() == assets::AssetKind::Scene)
        return {record.id, session.find_scene(record.id)->path};
    // Many draft assets from one import share the same checked destination.
    auto folder = roots.find(record.folder);
    if (folder == roots.end())
        folder = roots.emplace(record.folder, store.asset_folder_path(record.folder)).first;
    auto name = fs::path(assets::asset_id_string(record.id));
    return {record.id, folder->second / name.replace_extension(assets::native_asset_extension(record.kind()))};
}

ContentAssetPath display_path(scene::ProjectAuthoringSession const& session, assets::AssetRecord const& record, DraftRoots& roots) {
    try {
        return content_path(session, record, roots);
    } catch (std::exception const& error) {
        // Keep drafts selectable if a destination becomes invalid. Never use
        // this display-only fallback to resolve a write destination.
        core::log(core::LogLevel::Warning, "editor", error.what());
        if (auto const* saved = session.project()->asset_store().find(record.id))
            return {record.id, saved->path, false};
        auto name = fs::path(assets::asset_id_string(record.id));
        return {record.id,
                session.project()->content_mounts().front() / name.replace_extension(assets::native_asset_extension(record.kind()))};
    }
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
        if (!project_file)
            return std::optional(source);
        auto const* startup = project.asset_store().find(project.descriptor().startup_scene);
        return startup && startup->missing_dependency ? std::optional<fs::path>{} : project.find_startup_scene();
    };
    if (session_.project() && session_.project()->path() == *descriptor) {
        if (!project_file)
            return {session_.open_scene(source), false, false};

        // A live draft can outlast the saved startup Scene or a dependency.
        // Check the durable catalog before selecting a draft by identity.
        scene::NativeProject const saved(*descriptor);
        if (saved.descriptor().id != session_.project()->descriptor().id)
            throw std::runtime_error("The project identity changed on disk. Reopen the project.");
        auto const startup = saved.descriptor().startup_scene;
        if (!level_path(saved))
            return {{}, false, true, static_cast<bool>(startup)};
        return {load_scene(startup), false, true};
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
        if (!folder.empty() && !project->has_folder(directory)) {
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

std::vector<ContentAssetPath> EditorProject::content_paths() const { return content_paths(session_); }

std::vector<ContentAssetPath> EditorProject::content_paths(scene::ProjectAuthoringSession const& session) {
    std::vector<ContentAssetPath> paths;
    if (!session.project())
        return paths;
    auto const& store = session.project()->asset_store();
    paths.reserve(session.database()->records().size());
    std::unordered_set<fs::path> drawn;
    DraftRoots                   draft_roots;
    for (auto const& record : session.database()->records()) {
        paths.push_back(display_path(session, record, draft_roots));
        drawn.insert(paths.back().path);
    }
    // Hide old locations of draft moves/deletions. Incomplete manifests instead
    // remain visible as diagnostics without a live document identity.
    for (auto const& saved : store.entries()) {
        if (!drawn.contains(saved.path))
            paths.push_back({.id = {}, .path = saved.path, .missing_dependency = saved.missing_dependency});
    }
    for (auto const& folder : session.project()->folders())
        paths.push_back({.id = {}, .path = folder, .folder = true});
    return paths;
}

std::future<EditorProject::Saved> EditorProject::begin_save(scene::ProjectAuthoringSession::SaveDraft      draft,
                                                            std::optional<std::vector<scene::DocumentKey>> keys) const {
    // Admission transfers the private writer. Only its receipt can advance the live baseline.
    auto snapshot = std::make_unique<scene::ProjectAuthoringSession>(session_.stage_save(std::move(draft)));
    return core::async(core::Priority::Interactive, [save = std::move(snapshot), keys = std::move(keys)]() mutable {
        TAJS_PROFILE_SCOPE_CATEGORY("Import save", diagnostics::Category::Asset);
        auto                                         receipt = keys ? save->save(*keys) : save->save_all();
        std::optional<std::vector<ContentAssetPath>> paths;
        try {
            TAJS_PROFILE_SCOPE_CATEGORY("Import content paths", diagnostics::Category::Asset);
            paths = EditorProject::content_paths(*save);
        } catch (std::exception const& error) {
            // A failed browser update must not discard a durable receipt.
            core::log(core::LogLevel::Warning, "editor", error.what());
        }
        return Saved{std::move(save), std::move(receipt), std::move(paths)};
    });
}

void EditorProject::refresh_scenes() {
    std::vector<assets::NativeAssetEntry> next;
    DraftRoots                            roots;
    for (auto const& record : session_.database()->records()) {
        if (record.kind() != assets::AssetKind::Scene)
            continue;
        auto const*              saved = session_.project() ? session_.project()->asset_store().find(record.id) : nullptr;
        assets::NativeAssetEntry entry{};
        entry.metadata.id = record.id;
        entry.metadata.kind = record.kind();
        entry.metadata.name = record.name;
        entry.metadata.revision = saved ? saved->metadata.revision : 0;
        entry.path = session_.project() ? display_path(session_, record, roots).path : session_.find_scene(record.id)->path;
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
