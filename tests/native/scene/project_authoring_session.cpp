#include "tests/support/environment.h"
#include "engine/scene/authoring.h"
#include "engine/scene/component_edit.h"
#include "engine/entity_graph/native_graph.h"
#include "engine/scene/scene_instances.h"
#include "engine/assets/engine_content.h"
#include "engine/assets/native_import.h"
#include "engine/platform/image.h"
#include "engine/platform/png.h"
#include "engine/project/project_authoring_session.h"
#include "engine/runtime/play_session.h"
#include "engine/scene/components.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

namespace {
using namespace tajs;
using namespace tajs::scene;
namespace fs = std::filesystem;

std::string bytes(fs::path const& path) {
    auto const            file = find_native_project(path).value();
    project::ObjectReader reader(file);
    for (auto const& row : reader.snapshot().rows)
        if (project::native_files::same_path(file.parent_path() / row.path, path))
            return reader.text(row.manifest);
    throw std::runtime_error("Missing test Scene.");
}

void expect(bool condition, char const* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

template <typename Operation> void rejects(Operation operation, char const* message) {
    try {
        operation();
    } catch (std::exception const&) {
        return;
    }
    throw std::runtime_error(message);
}

struct Fixture {
    explicit Fixture(fs::path const& root)
        : directory(fs::absolute(root) / assets::asset_id_string(assets::new_asset_id())), project(directory / L"Documents.tproject") {
        assets::AssetDatabase catalog;
        first_material = catalog.duplicate(assets::engine_material_id, "Default Surface");
        second_material = catalog.create("Second material", assets::MaterialAsset{}, L"Materials");
        catalog.create_with_id(first_level, "Main", assets::SceneAsset{create_default_scene()}, L"Scenes");
        create_native_project(project, "Documents", catalog, first_level);
    }

    ~Fixture() {
        std::error_code error;
        static_cast<void>(fs::remove_all(directory, error));
    }

    fs::path        directory;
    fs::path        project;
    assets::AssetId first_level = assets::new_asset_id();
    assets::AssetId first_material, second_material;
};

DocumentKey level(assets::AssetId id) { return {DocumentKind::Scene, id}; }
DocumentKey asset(assets::AssetId id) { return {DocumentKind::Asset, id}; }

void rename_camera(ProjectAuthoringSession& session, assets::AssetId id, std::string_view name) {
    auto document = *session.find_scene(id)->document;
    set_entity_name(document, document.active_camera, name);
    session.commit({.scene = id, .document = std::move(document)});
}

void roughness(ProjectAuthoringSession& session, assets::AssetId id, std::string_view value) {
    auto catalog = std::make_shared<assets::AssetDatabase>(*session.database());
    expect(catalog->set_material_parameter(id, "roughness", value), "Fixture must stage a changed roughness.");
    session.commit({.database = std::move(catalog)});
}

float saved_roughness(Fixture const& fixture, assets::AssetId id) {
    NativeProject project(fixture.project);
    auto const    record = project.asset_store().load(id);
    return record.get<assets::MaterialAsset>()->surface.roughness;
}

void project_settings_lifecycle(fs::path const& root) {
    Fixture                 fixture(root);
    ProjectAuthoringSession session;
    expect(!session.settings_document(), "Project Settings requires an open project.");
    session.reset(std::make_unique<NativeProject>(fixture.project));
    auto const key = session.settings_document().value();
    expect(key == DocumentKey{DocumentKind::ProjectSettings, session.project()->descriptor().id},
           "Project Settings uses the persisted project identity.");

    auto const id = session.open_scene(session.project()->startup_scene());
    auto const saved_level = bytes(session.project()->startup_scene());
    rename_camera(session, id, "Unsaved camera");
    auto       draft = session.settings();
    auto const unchanged = session.commit({.settings = draft});
    expect(unchanged.documents.empty() && unchanged.render_inputs.empty() && !session.dirty(key),
           "Committing identical concrete settings must not dirty or invalidate any document.");

    edit_render_setting(draft.values, "exposure_ev", "2");
    auto const exposure = session.commit({.settings = draft});
    expect(exposure.documents == std::vector{key} && exposure.render_inputs == std::vector{key},
           "A change to effective exposure identifies the settings render input.");
    auto const saved = session.save(key);
    expect(saved.documents == std::vector{key} && saved.render_inputs.empty() && !session.dirty(key) && session.dirty(level(id)) &&
               bytes(session.project()->startup_scene()) == saved_level,
           "Saving Project Settings advances only the descriptor baseline.");

    ProjectAuthoringSession reloaded;
    reloaded.reset(std::make_unique<NativeProject>(fixture.project));
    expect(reloaded.settings_document() == key && reloaded.settings() == draft,
           "Project Settings retains its identity and saved contents when reopened.");
    rejects([&] { session.save({DocumentKind::ProjectSettings, assets::new_asset_id()}); }, "Save rejects a foreign project identity.");

    expect(session.restore(HistoryDirection::Undo).documents == std::vector{key} && session.dirty(key),
           "Undo restores the settings edit and updates its dirty state.");
    expect(session.discard(key).documents == std::vector{key} && session.settings() == draft && !session.dirty(key),
           "Discard restores Project Settings to its saved baseline.");
    expect(session.restore(HistoryDirection::Undo).documents == std::vector{key} && session.dirty(key) && session.dirty(level(id)),
           "Undo restores a discarded settings draft independently of Scene drafts.");
    expect(session.restore(HistoryDirection::Redo).documents == std::vector{key} && !session.dirty(key),
           "Redo restores the settings discard.");
}

void diagnostics_settings_lifecycle(fs::path const& root) {
    Fixture                 fixture(root);
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.project));
    auto const key = *session.settings_document();
    auto const original_render = session.settings().values;
    auto       draft = session.settings();
    edit_diagnostics_setting(draft.diagnostics, "gpu_timestamps", "false");
    edit_diagnostics_setting(draft.diagnostics, "pre_trigger_ms", "8000");
    auto changed = session.commit({.settings = draft});
    expect(changed.documents == std::vector{key} && changed.render_inputs.empty() && session.dirty(key),
           "Diagnostics edits dirty Project Settings without invalidating rendering or progressive history.");
    auto undone = session.restore(HistoryDirection::Undo);
    expect(undone.documents == std::vector{key} && undone.render_inputs.empty() && !session.dirty(key),
           "Undo restores concrete diagnostics defaults without a render invalidation.");
    expect(session.restore(HistoryDirection::Redo).render_inputs.empty() && session.settings() == draft,
           "Redo restores the diagnostics snapshot independently of render settings.");
    static_cast<void>(session.save(key));
    ProjectAuthoringSession reopened;
    reopened.reset(std::make_unique<NativeProject>(fixture.project));
    expect(reopened.settings() == draft && reopened.settings().values == original_render,
           "Saving Diagnostics preserves all rendering values and survives reopening.");
    edit_diagnostics_setting(draft.diagnostics, "gpu_timestamps", std::nullopt);
    static_cast<void>(reopened.commit({.settings = draft}));
    expect(reopened.settings().diagnostics.gpu_timestamps && reopened.settings().diagnostics.pre_trigger_ms == 8000,
           "A field reset affects only its concrete default, not the rest of Diagnostics.");
    static_cast<void>(reopened.save(key));
    expect(NativeProject(fixture.project).descriptor().render_settings == draft, "Reset diagnostics values persist exactly.");
}

void specific_saves_and_identity(fs::path const& root) {
    Fixture                 fixture(root);
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.project));
    auto const first = session.open_scene(session.project()->startup_scene());
    expect(first == fixture.first_level, "Project creation preserves a supplied startup Scene ID.");
    auto const path = session.project()->startup_scene().parent_path() / L"Second.tscene";
    auto const second = session.add_scene(create_default_scene(), "Second", path);
    expect(session.dirty(level(second)), "A new native Scene requires its first save even before property edits.");
    auto const original_first = bytes(session.project()->startup_scene());
    auto const original_second_material = saved_roughness(fixture, fixture.second_material);
    rename_camera(session, first, "Unsaved first Scene");
    roughness(session, fixture.second_material, "0.37");
    roughness(session, fixture.first_material, "0.82");
    auto const save_material = session.save(asset(fixture.first_material));
    expect(save_material.documents == std::vector{asset(fixture.first_material)} && !session.dirty(asset(fixture.first_material)) &&
               session.dirty(asset(fixture.second_material)) && session.dirty(level(first)) && session.dirty(level(second)),
           "Save Material advances only its saved baseline.");
    expect(std::abs(saved_roughness(fixture, fixture.first_material) - .82F) < .0001F &&
               saved_roughness(fixture, fixture.second_material) == original_second_material &&
               bytes(session.project()->startup_scene()) == original_first && !fs::exists(path),
           "Save Material publishes exactly its requested file to disk.");

    auto const undo_material = session.restore(HistoryDirection::Undo);
    expect(undo_material.documents == std::vector{asset(fixture.first_material)} && session.dirty(level(first)) &&
               session.find_scene(first)->document->record_at(0).name == "Unsaved first Scene",
           "Material Undo affects only the Material even when unrelated Scene drafts are loaded.");
    session.restore(HistoryDirection::Redo);
    auto const save_scene = session.save(level(second));
    expect(save_scene.documents == std::vector{level(second)} && session.project()->read_scene(path).id == second &&
               session.dirty(level(first)) && session.dirty(asset(fixture.second_material)),
           "First Scene save preserves its draft identity and leaves unrelated edits dirty.");

    rename_camera(session, second, "Unsaved second Scene");
    auto const moved = session.project()->startup_scene().parent_path() / L"Renamed.tscene";
    expect(session.relocate_scene(second, moved, "Renamed") == second && !fs::exists(path) && session.open_scene(moved) == second &&
               session.dirty(level(second)) && session.find_scene(second)->document->record_at(0).name == "Unsaved second Scene",
           "Rename keeps the registered identity and its dirty draft.");
    auto const fork_path = session.project()->startup_scene().parent_path() / L"Fork.tscene";
    auto const fork = session.save_scene_as(second, fork_path);
    expect(fork != second && session.project()->read_scene(fork_path).id == fork && session.dirty(level(second)) &&
               session.project()->read_scene(moved).get<assets::SceneAsset>()->graph.record_at(0).name != "Unsaved second Scene" &&
               session.find_scene(fork)->document->record_at(0).name == "Unsaved second Scene",
           "Save As publishes a new identity and the working content while preserving the original draft and saved file.");
    session.save_all();
    expect(!session.dirty() &&
               session.project()->read_scene(moved).get<assets::SceneAsset>()->graph.record_at(0).name == "Unsaved second Scene" &&
               std::abs(saved_roughness(fixture, fixture.second_material) - .37F) < .0001F,
           "Save All publishes all remaining drafts in the project.");
}

void startup_scene_selection(fs::path const& root) {
    Fixture                 fixture(root);
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.project));
    auto const first_path = session.project()->startup_scene();
    auto const first = session.open_scene(first_path);
    auto const second_path = session.project()->startup_scene().parent_path() / L"Second.tscene";
    auto const second = session.add_scene(create_default_scene(), "Second", second_path);
    rejects([&] { session.set_startup_scene(second); }, "An unsaved Scene cannot become the startup Scene.");
    expect(session.project()->startup_scene() == first_path && !fs::exists(second_path),
           "Rejecting an unsaved Scene leaves the original selection and draft intact.");
    session.save(level(second));

    auto const first_contents = bytes(first_path);
    auto const second_contents = bytes(second_path);
    auto const original_settings = session.project()->descriptor().render_settings;
    rename_camera(session, first, "A pending camera edit");
    auto const    pending_actions = session.unsaved_actions();
    NativeProject stale(fixture.project);

    session.set_startup_scene(second);
    session.set_startup_scene(second);
    auto const key = session.settings_document().value();
    expect(session.dirty(key) && session.unsaved_actions() == pending_actions + 1 &&
               NativeProject(fixture.project).startup_scene() == first_path,
           "Selecting startup stages just one project action until saved.");
    session.restore(HistoryDirection::Undo, key);
    expect(!session.dirty(key) && session.dirty(level(first)), "Startup Undo preserves the camera draft.");
    session.restore(HistoryDirection::Redo, key);
    session.save(key);
    rejects([&] { stale.set_startup_scene(second); }, "A stale descriptor cannot publish a startup Scene selection.");
    rejects([&] { stale.set_startup_scene(first); }, "Even a same-ID selection must reject a stale descriptor.");
    expect(session.project()->startup_scene() == second_path && session.unsaved_actions() == pending_actions &&
               session.dirty(level(first)) && session.can_undo(),
           "Startup selection updates independently of open drafts and undo history.");
    session.restore(HistoryDirection::Undo, level(first));
    expect(!session.dirty(level(first)) && session.project()->startup_scene() == second_path,
           "Scoped Scene Undo preserves the persisted startup choice.");

    ProjectAuthoringSession reopened;
    reopened.reset(std::make_unique<NativeProject>(fixture.project));
    auto const& project = *reopened.project();
    expect(reopened.open_scene(project.startup_scene()) == second && project.descriptor().render_settings == original_settings,
           "Reopening uses the chosen Scene without changing other project settings.");
    expect(bytes(first_path) == first_contents && bytes(second_path) == second_contents,
           "Changing the startup Scene must not change either Scene file, identity, or references.");
    reopened.set_startup_scene({});
    reopened.save_all();
    NativeProject overview(fixture.project);
    expect(!overview.descriptor().startup_scene && !overview.find_startup_scene() && overview.scenes().size() == 2,
           "Overview mode retains both saved documents without designating a startup Scene.");
    rejects([&] { static_cast<void>(overview.startup_scene()); },
            "Headless consumers must choose a Scene explicitly when no startup is set.");
    overview.set_startup_scene(first);
    expect(overview.startup_scene() == first_path, "A saved Scene can become the startup again.");
}

void shared_save_history(fs::path const& root) {
    Fixture                 fixture(root);
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.project));
    auto const first = session.open_scene(session.project()->startup_scene());
    auto const path = session.project()->startup_scene().parent_path() / L"New.tscene";
    auto const second = session.add_scene(create_default_scene(), "New", path);
    expect(session.unsaved_actions() == 1, "Creating a Scene is a single dirty action.");
    session.restore(HistoryDirection::Undo);
    expect(!session.find_scene(second) && session.unsaved_actions() == 0, "Undo removes an unsaved Scene draft.");
    session.restore(HistoryDirection::Redo);
    session.save_all();
    expect(session.project()->read_scene(path).id == second && session.unsaved_actions() == 0, "Saving all publishes the restored Scene.");
    session.restore(HistoryDirection::Undo);
    expect(session.unsaved_actions() == 1 && session.dirty(level(second)), "Undo across a save marks the Scene removal dirty.");
    session.save_all();
    expect(!session.project()->asset_store().find(second) && !session.dirty(), "Saving an undone Scene creation removes its file.");
    session.restore(HistoryDirection::Redo);
    session.save_all();
    expect(session.project()->read_scene(path).id == second, "Redo after deletion restores the Scene with its original identity.");

    rename_camera(session, first, "Older level edit");
    auto draft = *session.find_scene(first)->document;
    set_entity_name(draft, draft.active_camera, "Most recent level edit");
    auto       catalog = std::make_shared<assets::AssetDatabase>(*session.database());
    auto const imported = catalog->create("Imported material", assets::MaterialAsset{});
    auto       settings = session.settings();
    edit_render_setting(settings.values, "exposure_ev", "2");
    session.commit({.settings = std::move(settings)});
    session.commit({.scene = first, .document = std::move(draft), .database = std::move(catalog)});
    expect(session.unsaved_actions() == 3, "A transaction spanning a Scene and an asset counts once.");
    std::array const selected{asset(imported)};
    session.save(selected);
    expect(session.unsaved_actions() == 3 && session.dirty(level(first)),
           "A partial save leaves the Scene's part of the same action pending.");
    session.save_all();
    expect(session.unsaved_actions() == 0, "The project has one saved state.");
    session.restore(HistoryDirection::Undo);
    expect(session.unsaved_actions() == 1 && session.dirty(asset(imported)), "Undoing a saved action creates one pending change.");
    session.restore(HistoryDirection::Undo);
    expect(session.unsaved_actions() == 2 && session.settings_dirty(), "Undo traverses settings and assets in the same history.");
    session.restore(HistoryDirection::Redo);
    session.restore(HistoryDirection::Redo);
    expect(session.unsaved_actions() == 0, "Redoing to the saved state clears the count.");
}

void first_project_save_history(fs::path const& root) {
    Fixture                 occupied(root);
    ProjectAuthoringSession session;
    auto const              id = session.add_scene({}, "Opening scene", {}, {}, true);
    auto                    catalog = std::make_shared<assets::AssetDatabase>(*session.database());
    EntityWorld             source;
    create_entity(source, *catalog, EntityTemplate::Group, {});
    auto const imported = catalog->create("Imported object", assets::SceneAsset{.graph = scene::SceneDocument{std::move(source)}});
    session.commit({.database = std::move(catalog)});
    auto       draft = *session.find_scene(id)->document;
    auto const placed = place_scene_instance(draft, *session.database(), imported);
    session.commit({.scene = id, .document = std::move(draft)});
    rejects([&] { session.publish_new_project(occupied.project, "Occupied", id); }, "The first save cannot replace an existing project.");
    expect(!session.project() && session.unsaved_actions() == 2, "A failed first save retains the standalone draft and history.");

    auto const destination = root / L"First save" / L"Documents.tproject";
    expect(session.publish_new_project(destination, "First save", id) == id && !session.dirty(),
           "First save preserves the Scene identity and establishes a clean baseline.");
    expect(session.find_scene(id)->name == "Opening scene" &&
               session.project()->read_scene(session.project()->startup_scene()).name == "Opening scene",
           "First save preserves an authored Scene name.");
    session.restore(HistoryDirection::Undo);
    expect(session.find_scene(id)->document->entities().empty() && session.database()->find(imported) && !session.dirty(asset(imported)) &&
               session.unsaved_actions() == 1,
           "Undo removes only the placement after first save.");
    session.restore(HistoryDirection::Redo);
    expect(session.find_scene(id)->document->get<LinkedSceneInstance>(placed).source == imported && !session.dirty(),
           "Redo restores the placement's original identity and returns to the saved baseline.");
    session.restore(HistoryDirection::Undo);
    session.restore(HistoryDirection::Undo);
    session.save_all();
    expect(session.project()->asset_store().find(imported) == nullptr, "The saved asset revision supports a later authored deletion.");
    session.restore(HistoryDirection::Redo);
    session.restore(HistoryDirection::Redo);
    session.save_all();
    expect(session.project()
                   ->read_scene(session.project()->startup_scene())
                   .get<assets::SceneAsset>()
                   ->graph.get<LinkedSceneInstance>(placed)
                   .source == imported,
           "Saving the restored asset and placement preserves their identities.");
}

void dependency_and_discard(fs::path const& root) {
    Fixture                 fixture(root);
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.project));
    auto const first = session.open_scene(session.project()->startup_scene());
    auto const new_path = session.project()->startup_scene().parent_path() / L"Dependent.tscene";
    auto const second = session.add_scene(create_default_scene(), "Dependent", new_path);
    auto       draft = *session.find_scene(second)->document;
    auto       sibling = *session.find_scene(first)->document;
    auto       catalog = std::make_shared<assets::AssetDatabase>(*session.database());
    catalog->set_material_parameter(fixture.first_material, "roughness", "0.73");
    auto const material = catalog->create("New assigned material", assets::MaterialAsset{}, L"Materials");
    auto const mesh_entity = create_entity(draft, *catalog, EntityTemplate::Box, {});
    auto const mesh = catalog->duplicate(draft.get<StaticMeshComponent>(mesh_entity).mesh, "Project box");
    draft.patch<StaticMeshComponent>(mesh_entity, [&](auto& component) { component.mesh = mesh; });
    auto const slot = catalog->find(mesh)->get<assets::StaticMeshAsset>()->slots.front().identifier();
    set_material_slot(draft, mesh_entity, slot, material);
    set_entity_name(sibling, sibling.active_camera, "Sibling edit in one transaction");
    session.commit({.scene = second,
                    .document = std::move(draft),
                    .database = std::move(catalog),
                    .additional_scenes = {{first, std::move(sibling)}}});
    auto const undone = session.restore(HistoryDirection::Undo);
    expect(std::ranges::contains(undone.documents, level(first)) && std::ranges::contains(undone.documents, level(second)) &&
               std::ranges::contains(undone.documents, asset(mesh)) && !session.dirty(level(first)) && !session.database()->find(mesh),
           "Both Scenes and the new Mesh undo together.");
    session.restore(HistoryDirection::Redo);
    rejects([&] { session.discard(asset(material)); }, "Discard must keep the Material used by an authored Scene draft.");
    expect(session.database()->find(material) && session.dirty(asset(material)) && session.dirty(level(second)) && session.can_undo(),
           "A rejected discard preserves its draft, dependents, and history.");

    auto const writes = session.save(level(second));
    expect(writes.documents.size() == 3 && std::ranges::contains(writes.documents, asset(material)) &&
               std::ranges::contains(writes.documents, asset(mesh)) && session.dirty(level(first)) &&
               session.dirty(asset(fixture.first_material)),
           "Save Scene publishes new Mesh and Material dependencies, leaving compatible saved dependencies and sibling drafts alone.");
    NativeProject reopened(fixture.project);
    expect(reopened.asset_store().find(material) && reopened.asset_store().find(mesh) && reopened.read_scene(new_path).id == second &&
               reopened.read_scene(reopened.startup_scene()).get<assets::SceneAsset>()->graph.record_at(0).name !=
                   "Sibling edit in one transaction",
           "The Scene and its required asset writes are visible as one batch on disk.");

    session.discard(level(first));
    expect(!session.dirty(level(first)), "Discard restores the selected Scene's saved baseline.");
    expect(session.restore(HistoryDirection::Undo).documents == std::vector{level(first)} && session.dirty(level(first)),
           "Undo of Discard restores the dirty Scene as its explicit target.");
    auto const untitled =
        session.add_scene(create_default_scene(), "Untitled", session.project()->startup_scene().parent_path() / L"Untitled.tscene");
    session.discard(level(untitled));
    expect(!session.find_scene(untitled) && !session.dirty(level(untitled)), "Discard drops the live unsaved Scene draft.");
    session.restore(HistoryDirection::Undo);
    expect(session.find_scene(untitled)->document && session.dirty(level(untitled)), "Undo restores the unsaved draft under the same ID.");

    ProjectAuthoringSession fresh;
    fresh.reset(std::make_unique<NativeProject>(fixture.project));
    auto changed_slots = std::make_shared<assets::AssetDatabase>(*fresh.database());
    auto mesh_record = *changed_slots->find(mesh)->get<assets::StaticMeshAsset>();
    mesh_record.slots.front().id = "replacement_slot";
    changed_slots->replace(mesh, std::move(mesh_record));
    rejects([&] { fresh.commit({.database = std::move(changed_slots)}); },
            "An unopened saved Scene's material overrides protect the Mesh slot it uses.");
    auto removed_material = std::make_shared<assets::AssetDatabase>(*fresh.database());
    rejects([&] { removed_material->erase(material); }, "An unopened saved Scene prevents deleting its assigned Material.");
    expect(!fresh.dirty() && !fresh.can_undo(), "Rejected dependency edits leave a clean authoring session and no history entry.");

    expect(fresh.open_scene(new_path) == second, "Open Scene keeps the persisted ID.");
    auto updated = *fresh.find_scene(second)->document;
    set_material_slot(updated, mesh_entity, slot, {});
    removed_material->replace(second, assets::SceneAsset{std::move(updated)});
    removed_material->erase(material);
    fresh.commit({.database = std::move(removed_material)});
    rejects([&] { fresh.save(asset(material)); }, "The saved Scene still needs its Material until the reference change is saved too.");
    expect(fresh.dirty(asset(material)) && fresh.dirty(level(second)), "A rejected partial save preserves both related drafts.");
    fresh.save_all();
    NativeProject published(fixture.project);
    expect(!published.asset_store().find(material) && !fresh.dirty(), "Save All can publish the Scene edit and Material removal together.");

    auto        updated_assets = std::make_shared<assets::AssetDatabase>(*fresh.database());
    auto const  transient = updated_assets->create("Recovered Material", assets::MaterialAsset{}, L"Materials");
    DocumentKey transient_key{DocumentKind::Asset, transient};
    fresh.commit({.database = std::move(updated_assets)});
    fresh.discard(transient_key);
    expect(!fresh.database()->find(transient), "Discard drops a Material that has never been saved.");
    fresh.restore(HistoryDirection::Undo);
    fresh.save(transient_key);
    fresh.restore(HistoryDirection::Redo);
    expect(fresh.database()->find(transient) && !fresh.dirty(transient_key) && fresh.project()->asset_store().find(transient),
           "Redo of Discard keeps the authored Material saved after Undo.");
}

void refresh_external_documents(fs::path const& root) {
    Fixture                 fixture(root);
    ProjectAuthoringSession local;
    local.reset(std::make_unique<NativeProject>(fixture.project));
    auto const first = local.open_scene(local.project()->startup_scene());
    auto const source = local.project()->startup_scene().parent_path() / L"Sibling.tscene";
    auto const deleted = local.add_scene(create_default_scene(), "Sibling", source);
    rename_camera(local, deleted, "Saved sibling camera");
    local.save(level(deleted));
    expect(local.can_undo(), "The fixture has history before refresh.");
    expect(local.refresh().documents.empty() && local.can_undo(), "An unchanged refresh retains history.");

    ProjectAuthoringSession external;
    external.reset(std::make_unique<NativeProject>(fixture.project));
    external.open_scene(external.project()->startup_scene());
    external.open_scene(source);
    rename_camera(external, first, "Camera changed externally");
    roughness(external, fixture.first_material, "0.41");
    auto settings = external.settings();
    edit_render_setting(settings.values, "exposure_ev", "2");
    external.commit({.settings = settings});
    external.save_all();
    auto const moved = external.project()->startup_scene().parent_path() / L"Renamed.tscene";
    external.relocate_scene(first, moved, "Renamed");
    external.delete_scene(deleted, {});
    external.save_all();

    rename_camera(local, first, "Local unsaved camera");
    rejects([&] { local.refresh(); }, "An external refresh must never replace unsaved drafts.");
    expect(local.dirty(level(first)) && local.can_undo() &&
               local.find_scene(first)->document->record_at(0).name == "Local unsaved camera" && local.find_scene(deleted)->document &&
               local.settings() != settings,
           "A rejected refresh preserves local state and history.");
    local.discard(level(first));
    auto const changed = local.refresh();
    expect(changed.documents.size() == 4U && std::ranges::contains(changed.documents, level(first)) &&
               std::ranges::contains(changed.documents, level(deleted)) &&
               std::ranges::contains(changed.documents, asset(fixture.first_material)) &&
               std::ranges::contains(changed.documents, *local.settings_document()),
           "Refresh identifies the externally edited asset and settings and the moved and deleted Scenes.");
    expect(!local.dirty() && !local.can_undo() && !local.can_redo() && !local.find_scene(deleted) &&
               local.find_scene(first)->path == moved && local.settings() == settings &&
               local.find_scene(first)->document->record_at(0).name == "Camera changed externally" &&
               std::abs(local.database()->find(fixture.first_material)->get<assets::MaterialAsset>()->surface.roughness - .41F) < .0001F,
           "Refresh accepts the external snapshot by document identity and invalidates history based on the old disk state.");

    auto const            file = local.project()->path();
    project::CatalogWrite corruption(file, false, project::ObjectReader(file).snapshot(true).generation);
    corruption.erase(assets::asset_id_string(first));
    corruption.commit();
    auto const removed_startup = local.refresh();
    expect(removed_startup.documents == std::vector{level(first)} && !local.find_scene(first) && !local.project()->find_startup_scene() &&
               local.project()->descriptor().startup_scene == first,
           "Refresh reports a deleted startup Scene and keeps the configured startup identity.");
}

void concurrent_save(fs::path const& root) {
    Fixture                 fixture(root);
    ProjectAuthoringSession current, other;
    current.reset(std::make_unique<NativeProject>(fixture.project));
    other.reset(std::make_unique<NativeProject>(fixture.project));
    auto const id = current.open_scene(current.project()->startup_scene());
    auto const before = bytes(current.project()->startup_scene());
    rename_camera(current, id, "Draft waiting for save");
    roughness(current, fixture.first_material, "0.61");
    auto frozen = current.freeze_save();
    auto successor = current.freeze_save(frozen.ticket());
    auto writer = current.stage_save(std::move(frozen));
    rename_camera(current, id, "Later draft");
    roughness(other, fixture.first_material, "0.47");
    other.save(asset(fixture.first_material));
    rejects([&] { writer.save_all(); }, "A failed queued save must not release its successor.");
    rejects([&] { static_cast<void>(current.stage_save(std::move(successor))); }, "A successor needs the preceding receipt.");
    EXPECT_EQ(current.find_scene(id)->document->record_at(0).name, "Later draft");
    current.restore(HistoryDirection::Undo, level(id));
    EXPECT_EQ(current.find_scene(id)->document->record_at(0).name, "Draft waiting for save");
    rejects([&] { current.save_all(); }, "Save All must reject a stale saved revision.");
    NativeProject reopened(fixture.project);
    expect(current.dirty(level(id)) && current.dirty(asset(fixture.first_material)) && current.can_undo() &&
               bytes(reopened.startup_scene()) == before && std::abs(saved_roughness(fixture, fixture.first_material) - .47F) < .0001F,
           "A conflicting asset save leaves Scene disk state, both drafts, and history unchanged.");
}

void authoring_validation_is_independent_of_render_payloads() {
    ProjectAuthoringSession session;
    assets::AssetDatabase   catalog;
    auto                    draft = create_default_scene();
    auto const              material = catalog.create("Authored Material", assets::MaterialAsset{});
    auto const              mesh_entity = create_entity(draft, catalog, EntityTemplate::Box, {});
    auto const              mesh_id = draft.record(draft.entities().back()).components.static_mesh->mesh;
    auto const              slot = catalog.find(mesh_id)->get<assets::StaticMeshAsset>()->slots.front().identifier();
    set_material_slot(draft, mesh_entity, slot, material);
    draft.active_environment = create_entity(draft, catalog, EntityTemplate::Environment, {});

    auto const environment = assets::new_asset_id();
    auto const texture = assets::new_asset_id();
    unsigned   payload_loads = 0;
    auto const unavailable_bulk = [&]() -> std::shared_ptr<assets::AssetPayload const> {
        ++payload_loads;
        throw std::runtime_error("Preview bulk is unavailable.");
    };
    std::vector records(catalog.records().begin(), catalog.records().end());
    records.push_back({.id = environment,
                       .name = "Deferred HDR",
                       .folder = {},
                       .source = {},
                       .source_key = {},
                       .payload = {},
                       .deferred_payload = std::make_shared<assets::DeferredAssetPayload>(assets::AssetKind::EnvironmentTexture,
                                                                                          std::vector<assets::AssetId>{}, unavailable_bulk),
                       .import_provenance = {}});
    records.push_back(
        {.id = texture,
         .name = "Deferred Texture",
         .folder = {},
         .source = {},
         .source_key = {},
         .payload = {},
         .deferred_payload = std::make_shared<assets::DeferredAssetPayload>(assets::AssetKind::Texture2D, std::vector<assets::AssetId>{},
                                                                            unavailable_bulk, assets::TextureCompression::None),
         .import_provenance = {}});
    auto assets = std::make_shared<assets::AssetDatabase>(assets::AssetDatabase::from_records(records));
    assets->set_material_texture(material, "base_color_texture", assets::AssetTextureBinding{texture});
    draft.patch<Environment>(draft.active_environment, [&](auto& component) { component.texture = environment; });
    session.reset({}, std::move(assets));
    auto const id = session.add_scene(std::move(draft), "Headless Scene");
    auto       renamed = *session.find_scene(id)->document;
    set_entity_name(renamed, renamed.active_camera, "Renamed Camera");
    auto const metadata = session.commit({.scene = id, .document = std::move(renamed)});
    expect(metadata.documents == std::vector{level(id)} && metadata.render_inputs.empty() && payload_loads == 0,
           "Scene metadata edits publish without loading unavailable preview bulk or rebuilding the viewport.");
    expect(session.restore(HistoryDirection::Undo).render_inputs.empty() && session.restore(HistoryDirection::Redo).render_inputs.empty(),
           "Undo and Redo preserve the same metadata-only change semantics.");

    auto edited_assets = std::make_shared<assets::AssetDatabase>(*session.database());
    edited_assets->rename(material, "Renamed Material");
    expect(session.commit({.database = edited_assets}).render_inputs.empty(), "Renaming an asset preserves render inputs.");
    edited_assets = std::make_shared<assets::AssetDatabase>(*session.database());
    edited_assets->set_material_parameter(material, "roughness", "0.71");
    expect(session.commit({.database = edited_assets}).render_inputs == std::vector{asset(material)} && payload_loads == 0,
           "A material parameter edit identifies the affected asset without loading texture pixels.");

    auto moved = *session.find_scene(id)->document;
    set_world_position(moved, mesh_entity, {1, 2, 3});
    expect(session.commit({.scene = id, .document = std::move(moved)}).render_inputs == std::vector{level(id)},
           "A transform edit identifies the affected render inputs.");

    auto invalid = *session.find_scene(id)->document;
    invalid.patch<Environment>(invalid.active_environment, [&](auto& component) { component.texture = material; });
    rejects([&] { session.commit({.scene = id, .document = std::move(invalid)}); },
            "Headless validation must reject an environment reference with the wrong asset type.");
    auto invalid_assets = std::make_shared<assets::AssetDatabase>(*session.database());
    invalid_assets->set_material_texture(material, "base_color_texture", assets::AssetTextureBinding{texture, 1});
    rejects([&] { session.commit({.database = invalid_assets}); },
            "Headless validation must reject a binding to a UV channel missing from referenced geometry.");
    expect(payload_loads == 0, "Validating component types and material mappings does not load preview bulk.");
}

void saved_levels_protect_material_compatibility(fs::path const& root) {
    Fixture                 fixture(root);
    ProjectAuthoringSession setup;
    setup.reset(std::make_unique<NativeProject>(fixture.project));
    auto const id = setup.open_scene(setup.project()->startup_scene());
    auto       document = *setup.find_scene(id)->document;
    auto       catalog = std::make_shared<assets::AssetDatabase>(*setup.database());
    auto const mesh_entity = create_entity(document, *catalog, EntityTemplate::Box, {});
    auto const mesh = document.record(document.entities().back()).components.static_mesh->mesh;
    auto const slot = std::string(catalog->find(mesh)->get<assets::StaticMeshAsset>()->slots.front().identifier());
    auto const png_path = fixture.directory / L"Color.png";
    platform::write_png(png_path, 1, 1, {128, 64, 32, 255});
    auto image = std::make_shared<assets::ImageAsset>();
    {
        std::ifstream file(png_path, std::ios::binary);
        image->encoded.assign(std::istreambuf_iterator<char>(file), {});
    }
    auto const texture = catalog->create("Color", assets::Texture2DAsset{.image = std::move(image)});
    catalog->set_material_texture(fixture.second_material, "base_color_texture", assets::AssetTextureBinding{texture});
    set_material_slot(document, mesh_entity, slot, fixture.second_material);
    setup.commit({.scene = id, .document = std::move(document), .database = std::move(catalog)});
    setup.save_all();

    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.project));
    auto edited = std::make_shared<assets::AssetDatabase>(*session.database());
    edited->set_material_texture(fixture.second_material, "base_color_texture", assets::AssetTextureBinding{texture, 1});
    rejects([&] { session.commit({.database = edited}); }, "An unopened Scene protects the UV channel of its assigned Material.");
    expect(!session.dirty() && !session.can_undo(), "Rejection preserves the clean session and its history.");

    session.open_scene(session.project()->startup_scene());
    auto repaired = *session.find_scene(id)->document;
    set_material_slot(repaired, mesh_entity, slot, {});
    session.commit({.scene = id, .document = std::move(repaired), .database = std::move(edited)});
    auto const key = asset(fixture.second_material);
    rejects([&] { session.save(key); }, "A partial save cannot invalidate the older saved version of a repaired Scene.");
    expect(session.dirty(key) && session.dirty(level(id)), "A rejected partial save leaves both edited drafts available.");
    session.save_all();
    ProjectAuthoringSession reopened;
    reopened.reset(std::make_unique<NativeProject>(fixture.project));
    expect(!session.dirty() && reopened.open_scene(reopened.project()->startup_scene()) == id &&
               reopened.database()->resolve_authored_material(fixture.second_material).textures.front().texcoord == 1,
           "Save All atomically publishes the compatible combination of Scene and Material.");

    auto&      project = *reopened.project();
    auto const before = project.read_scene(project.startup_scene());
    auto       invalid_level = before.get<assets::SceneAsset>()->graph;
    set_material_slot(invalid_level, mesh_entity, slot, fixture.second_material);
    auto invalid = before;
    ++invalid.revision;
    invalid.payload = std::make_shared<assets::AssetPayload const>(assets::SceneAsset{invalid_level});
    assets::NativeAssetWrite write{invalid, before.revision, {}};
    rejects([&] { project.write(std::span(&write, 1)); },
            "NativeProject must reject a staged Scene with an incompatible material binding.");
    expect(project.read_scene(project.startup_scene()).revision == before.revision,
           "Rejecting a staged Scene preserves the original document and its revision.");

    auto reusable = std::make_shared<assets::AssetDatabase>(*reopened.database());
    set_material_slot(invalid_level, mesh_entity, slot, fixture.first_material);
    auto const composition = reusable->create("Unused Scene", capture_scene(invalid_level, mesh_entity));
    reopened.commit({.database = reusable});
    reopened.save(asset(composition));
    reusable = std::make_shared<assets::AssetDatabase>(*reopened.database());
    reusable->set_material_texture(fixture.first_material, "base_color_texture", assets::AssetTextureBinding{texture, 1});
    rejects([&] { reopened.commit({.database = reusable}); }, "An unused Scene protects the UV channel of its assigned Material.");
    auto const original = project.asset_store().find(fixture.first_material)->metadata.revision;
    auto const asset_write = assets::NativeAssetWrite{*reusable->find(fixture.first_material), original, {}};
    rejects([&] { project.write(std::span(&asset_write, 1)); },
            "NativeProject must validate saved Scene dependencies before publishing a Material.");
    expect(project.asset_store().find(fixture.first_material)->metadata.revision == original && !reopened.dirty(),
           "Rejecting a Scene dependency change preserves the saved asset, its revision, and the session.");
}
} // namespace

TEST(SceneProjectAuthoringSession, ProjectSettingsLifecycle) {
    tajs::test::TestDirectory temp;
    project_settings_lifecycle(temp.path());
}

TEST(SceneProjectAuthoringSession, SettingsOnlySavePreservesUnloadedStartup) {
    test::TestDirectory     scratch;
    Fixture                 fixture(scratch.path());
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.project), std::make_shared<assets::AssetDatabase const>());
    auto const first = session.project()->descriptor().startup_scene;
    auto const path = session.project()->startup_scene();
    auto const before = bytes(path);
    auto       settings = session.settings();
    edit_render_setting(settings.values, "exposure_ev", "2");
    session.commit({.settings = settings});
    session.save(session.settings_document().value());
    NativeProject disk(fixture.project);
    EXPECT_EQ(disk.descriptor().startup_scene, first);
    EXPECT_EQ(disk.descriptor().render_settings, settings);
    EXPECT_EQ(bytes(path), before);
    EXPECT_FALSE(session.find_scene(first));
}

TEST(SceneProjectAuthoringSession, DiagnosticsSettingsLifecycle) {
    tajs::test::TestDirectory temp;
    diagnostics_settings_lifecycle(temp.path());
}

TEST(SceneProjectAuthoringSession, SpecificSavesAndIdentity) {
    tajs::test::TestDirectory temp;
    specific_saves_and_identity(temp.path());
}

TEST(SceneProjectAuthoringSession, StartupLevelSelection) {
    tajs::test::TestDirectory temp;
    startup_scene_selection(temp.path());
}

TEST(SceneProjectAuthoringSession, StartupDeletionAndUndoShareOneSaveBoundary) {
    test::TestDirectory     scratch;
    Fixture                 fixture(scratch.path());
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.project));
    auto const path = session.project()->startup_scene();
    auto const first = session.open_scene(path);
    auto const other = session.add_scene(create_default_scene(), "Other");
    session.save_all();
    auto const key = session.settings_document().value();
    rename_camera(session, other, "Leave this dirty");
    session.delete_scene(first, other);
    EXPECT_EQ(NativeProject(fixture.project).startup_scene(), path);
    EXPECT_FALSE(session.find_scene(first));
    EXPECT_TRUE(session.dirty(key));
    EXPECT_EQ(session.unsaved_actions(), 2U);
    auto frozen = session.freeze_save();
    session.restore(HistoryDirection::Undo, key);
    ASSERT_TRUE(session.find_scene(first));
    EXPECT_FALSE(session.dirty(key));
    auto writer = session.stage_save(std::move(frozen));
    auto saved = writer.save(key);
    session.accept_save(std::move(writer), saved);
    NativeProject disk(fixture.project);
    EXPECT_EQ(disk.descriptor().startup_scene, other);
    EXPECT_FALSE(disk.asset_store().find(first));
    EXPECT_TRUE(session.dirty(level(other)));
    EXPECT_TRUE(session.dirty(level(first)));
    EXPECT_TRUE(session.dirty(key));
    session.save(key);
    NativeProject restored(fixture.project);
    EXPECT_EQ(restored.startup_scene(), path);
    EXPECT_EQ(restored.read_scene(path).id, first);
    EXPECT_EQ(session.unsaved_actions(), 1U);
    session.restore(HistoryDirection::Redo, level(first));
    session.save_all();
    EXPECT_FALSE(NativeProject(fixture.project).asset_store().find(first));
    EXPECT_FALSE(session.dirty());
}

TEST(SceneProjectAuthoringSession, StartupClearAndDeleteRejectStaleDescriptorTogether) {
    test::TestDirectory     scratch;
    Fixture                 fixture(scratch.path());
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.project));
    auto const first = session.project()->descriptor().startup_scene;
    session.delete_scene(first, {});
    NativeProject(fixture.project).set_startup_scene({});
    EXPECT_THROW(session.save_all(), std::runtime_error);
    EXPECT_TRUE(NativeProject(fixture.project).asset_store().find(first));
    EXPECT_TRUE(session.dirty(level(first)));
    session.restore(HistoryDirection::Undo);
    EXPECT_TRUE(session.find_scene(first));
    EXPECT_FALSE(session.dirty());
}

TEST(SceneProjectAuthoringSession, StartupCannotOutliveItsSceneThroughScopedUndo) {
    test::TestDirectory     scratch;
    Fixture                 fixture(scratch.path());
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.project));
    auto const first = session.startup_scene();
    auto const other = session.add_scene(create_default_scene(), "Other");
    session.save_all();
    session.set_startup_scene(other);
    EXPECT_TRUE(session.restore(HistoryDirection::Undo, level(other)).documents.empty());
    EXPECT_EQ(session.startup_scene(), other);
    ASSERT_TRUE(session.find_scene(other));
    session.delete_scene(other, first);
    auto const key = session.settings_document().value();
    EXPECT_TRUE(session.dirty(key));
    session.save(key);
    NativeProject disk(fixture.project);
    EXPECT_EQ(disk.descriptor().startup_scene, first);
    EXPECT_FALSE(disk.asset_store().find(other));
    EXPECT_FALSE(session.dirty());
}

TEST(SceneProjectAuthoringSession, SavedDeletionUndoRestoresTheRegisteredPath) {
    test::TestDirectory     scratch;
    Fixture                 fixture(scratch.path());
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.project));
    auto const path = session.project()->startup_scene().parent_path() / L"CustomPath.tscene";
    auto const id = session.add_scene(create_default_scene(), "Display Name", path);
    auto       draft = *session.find_scene(id)->document;
    set_entity_name(draft, draft.active_camera, "Saved together");
    auto       catalog = std::make_shared<assets::AssetDatabase>(*session.database());
    auto const material = catalog->create("Sibling material", assets::MaterialAsset{});
    session.commit({.scene = id, .document = std::move(draft), .database = std::move(catalog)});
    session.save_all();
    ASSERT_EQ(session.project()->read_scene(path).id, id);
    auto const renamed = path.parent_path() / L"Renamed.tscene";
    session.relocate_scene(id, renamed, "Renamed");
    session.delete_scene(id);
    auto writer = session.stage_save();
    auto receipt = writer.save_all();
    session.accept_save(std::move(writer), receipt);
    EXPECT_FALSE(NativeProject(fixture.project).asset_store().find(id));
    session.restore(HistoryDirection::Undo);
    ASSERT_TRUE(session.find_scene(id));
    EXPECT_EQ(session.find_scene(id)->path, renamed);
    // The restored Scene is now a draft. Reversing the previous rename
    // must restore the custom path without publishing the draft.
    session.restore(HistoryDirection::Undo);
    EXPECT_FALSE(NativeProject(fixture.project).asset_store().find(id));
    EXPECT_EQ(session.find_scene(id)->name, "Display Name");
    EXPECT_EQ(session.find_scene(id)->path, path);
    session.save_all();
    EXPECT_EQ(NativeProject(fixture.project).read_scene(path).id, id);
    session.delete_scene(id);
    auto deleting = session.freeze_save();
    session.restore(HistoryDirection::Undo);
    auto restoring = session.freeze_save(deleting.ticket());
    for (auto& request : {deleting, restoring}) {
        auto queued = session.stage_save(request);
        auto committed = queued.save_all();
        session.accept_save(std::move(queued), committed);
    }
    EXPECT_EQ(NativeProject(fixture.project).read_scene(path).id, id);
    ASSERT_TRUE(session.can_restore(HistoryDirection::Undo, asset(material)));
    session.restore(HistoryDirection::Undo, asset(material));
    EXPECT_FALSE(session.database()->find(material));
    EXPECT_NE(session.find_scene(id)->document->record_at(0).name, "Saved together");
}

TEST(SceneProjectAuthoringSession, SharedSaveHistory) {
    tajs::test::TestDirectory temp;
    shared_save_history(temp.path());
}

TEST(SceneProjectAuthoringSession, ScopedHistory) {
    test::TestDirectory     scratch;
    Fixture                 fixture(scratch.path());
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.project));
    auto const containing = session.open_scene(session.project()->startup_scene());
    auto const source = session.add_scene(create_default_scene(), "Source");
    session.save(level(source));
    session.reset(std::make_unique<NativeProject>(fixture.project));
    auto const original = session.find_scene(source)->document->record_at(0).name;

    rename_camera(session, source, "Source edit");
    rename_camera(session, containing, "Containing edit");
    ASSERT_TRUE(session.can_restore(HistoryDirection::Undo, level(source)));
    EXPECT_EQ(session.restore(HistoryDirection::Undo, level(source)).documents, std::vector{level(source)});
    EXPECT_EQ(session.find_scene(source)->document->record_at(0).name, original);
    EXPECT_EQ(session.find_scene(containing)->document->record_at(0).name, "Containing edit");
    EXPECT_FALSE(session.can_restore(HistoryDirection::Undo, level(source)));
    EXPECT_EQ(session.restore(HistoryDirection::Redo, level(source)).documents, std::vector{level(source)});
    EXPECT_EQ(session.find_scene(source)->document->record_at(0).name, "Source edit");

    auto first = *session.find_scene(source)->document;
    auto second = *session.find_scene(containing)->document;
    set_entity_name(first, first.active_camera, "Grouped source edit");
    set_entity_name(second, second.active_camera, "Grouped containing edit");
    session.commit({.scene = source, .document = std::move(first), .additional_scenes = {{containing, std::move(second)}}});
    // Saving and undo, DESIGN.md. Either participant can restore the whole
    // action. A later edit to an independent document must survive both ways.
    roughness(session, fixture.second_material, "0.61");
    auto const proposal = session.preview_restore(HistoryDirection::Undo, level(source));
    ASSERT_EQ(proposal.documents.size(), 2U);
    auto const summary = session.preview_restore(HistoryDirection::Undo, level(source), 1U);
    EXPECT_EQ(summary.document_count, 2U);
    EXPECT_EQ(summary.documents, std::vector{proposal.documents.front()});
    EXPECT_EQ(summary.action, proposal.action);
    EXPECT_EQ(session.history(HistoryDirection::Undo, level(source)).front().documents, proposal.documents);
    EXPECT_TRUE(std::ranges::contains(proposal.documents, "Source"));
    EXPECT_TRUE(std::ranges::contains(proposal.documents, session.find_scene(containing)->name));
    EXPECT_EQ(proposal.action, session.preview_restore(HistoryDirection::Undo, level(containing)).action);
    EXPECT_NE(proposal.action, session.preview_restore(HistoryDirection::Undo).action);
    ASSERT_TRUE(session.can_restore(HistoryDirection::Undo, level(source)));
    EXPECT_EQ(session.restore(HistoryDirection::Undo, level(source)).documents.size(), 2U);
    EXPECT_EQ(session.find_scene(source)->document->record_at(0).name, "Source edit");
    EXPECT_EQ(session.find_scene(containing)->document->record_at(0).name, "Containing edit");
    ASSERT_TRUE(session.can_restore(HistoryDirection::Redo, level(containing)));
    EXPECT_EQ(session.restore(HistoryDirection::Redo, level(containing)).documents.size(), 2U);
    EXPECT_EQ(session.find_scene(source)->document->record_at(0).name, "Grouped source edit");
    EXPECT_EQ(session.find_scene(containing)->document->record_at(0).name, "Grouped containing edit");
    EXPECT_FLOAT_EQ(session.database()->find(fixture.second_material)->get<assets::MaterialAsset>()->surface.roughness, .61F);
    EXPECT_EQ(session.restore(HistoryDirection::Undo, level(containing)).documents.size(), 2U);

    auto owned_scene = *session.find_scene(source)->document;
    set_entity_name(owned_scene, owned_scene.active_camera, "Grouped source and asset");
    auto catalog = std::make_shared<assets::AssetDatabase>(*session.database());
    ASSERT_TRUE(catalog->set_material_parameter(fixture.first_material, "roughness", "0.29"));
    session.commit({.scene = source, .document = std::move(owned_scene), .database = std::move(catalog)});
    roughness(session, fixture.first_material, "0.74");
    EXPECT_FALSE(session.can_restore(HistoryDirection::Undo, level(source)));
    EXPECT_TRUE(session.restore(HistoryDirection::Undo, level(source)).documents.empty());
    EXPECT_EQ(session.find_scene(source)->document->record_at(0).name, "Grouped source and asset");
    EXPECT_FLOAT_EQ(session.database()->find(fixture.first_material)->get<assets::MaterialAsset>()->surface.roughness, .74F);
    session.restore(HistoryDirection::Undo);
    ASSERT_TRUE(session.can_restore(HistoryDirection::Undo, level(source)));
    EXPECT_EQ(session.restore(HistoryDirection::Undo, asset(fixture.first_material)).documents.size(), 2U);
    EXPECT_EQ(session.find_scene(source)->document->record_at(0).name, "Source edit");
    EXPECT_FALSE(session.can_restore(HistoryDirection::Redo, asset(fixture.second_material)));
    session.restore(HistoryDirection::Redo, level(source));
    EXPECT_FLOAT_EQ(session.database()->find(fixture.first_material)->get<assets::MaterialAsset>()->surface.roughness, .29F);
}

TEST(SceneProjectAuthoringSession, UndoDiscardSkipsAnUnrelatedMaterialEdit) {
    test::TestDirectory     scratch;
    Fixture                 fixture(scratch.path());
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.project));
    auto const scene = level(fixture.first_level);
    session.open_scene(session.project()->startup_scene());
    rename_camera(session, fixture.first_level, "Discarded draft");
    session.discard(scene);
    roughness(session, fixture.first_material, "0.61");
    ASSERT_TRUE(session.can_restore(HistoryDirection::Undo, scene));
    session.restore(HistoryDirection::Undo, scene);
    EXPECT_EQ(session.find_scene(fixture.first_level)->document->record_at(0).name, "Discarded draft");
    EXPECT_TRUE(session.dirty(scene));
    EXPECT_FLOAT_EQ(session.database()->find(fixture.first_material)->get<assets::MaterialAsset>()->surface.roughness, .61F);
}

TEST(SceneProjectAuthoringSession, ScopedUndoCannotRemoveASceneUsedByALaterPlacement) {
    test::TestDirectory     scratch;
    Fixture                 fixture(scratch.path());
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.project));
    auto const source = session.add_scene(create_default_scene(), "Lamp");
    auto       room = *session.find_scene(fixture.first_level)->document;
    auto const unplaced = room;
    auto const placed = place_scene_instance(room, *session.database(), source);
    session.commit({.scene = fixture.first_level, .document = std::move(room)});
    EXPECT_FALSE(session.can_restore(HistoryDirection::Undo, level(source)));
    EXPECT_TRUE(session.restore(HistoryDirection::Undo, level(source)).documents.empty());
    EXPECT_NE(session.find_scene(source), nullptr);
    EXPECT_EQ(session.find_scene(fixture.first_level)->document->get<LinkedSceneInstance>(placed).source, source);
    session.restore(HistoryDirection::Undo, level(fixture.first_level));
    ASSERT_TRUE(session.can_restore(HistoryDirection::Undo, level(source)));
    session.restore(HistoryDirection::Undo, level(source));
    EXPECT_EQ(session.find_scene(source), nullptr);
    EXPECT_FALSE(session.can_restore(HistoryDirection::Redo, level(fixture.first_level)));
    session.restore(HistoryDirection::Redo, level(source));
    session.restore(HistoryDirection::Redo, level(fixture.first_level));
    EXPECT_EQ(session.find_scene(fixture.first_level)->document->get<LinkedSceneInstance>(placed).source, source);

    // Removing the placement allows us to undo creation first. Even the
    // newest remaining action now needs the missing Lamp to be restored.
    session.commit({.scene = fixture.first_level, .document = unplaced});
    ASSERT_TRUE(session.can_restore(HistoryDirection::Undo, level(source)));
    session.restore(HistoryDirection::Undo, level(source));
    EXPECT_EQ(session.find_scene(source), nullptr);
    EXPECT_FALSE(session.can_undo());
    EXPECT_FALSE(session.preview_restore(HistoryDirection::Undo).conflict.empty());
    EXPECT_FALSE(session.can_restore(HistoryDirection::Undo, level(fixture.first_level)));
    EXPECT_TRUE(session.restore(HistoryDirection::Undo).documents.empty());
    session.restore(HistoryDirection::Redo);
    session.restore(HistoryDirection::Undo, level(fixture.first_level));
    EXPECT_EQ(session.find_scene(fixture.first_level)->document->get<LinkedSceneInstance>(placed).source, source);
}

TEST(SceneProjectAuthoringSession, RegisteredComponentLifecycle) {
    test::TestDirectory     scratch;
    Fixture                 fixture(scratch.path());
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.project));
    SceneDocument source;
    auto const    owner = source.insert({.name = "Owner"});
    auto const    target = source.insert({.name = "Target", .parent = owner});
    struct RuntimeCache {
        int hits;
    };
    source.set<RuntimeCache>(owner, {17});
    edit_entity_component(source, owner, ComponentOperation::Attach, "test-link");
    TestLinkComponent const original{fixture.first_material, target, 3};
    source.set<TestLinkComponent>(owner, original);
    auto const descriptor = component_descriptor(ComponentKind::TestLink);
    ASSERT_TRUE(has_component(source.record(owner).components, descriptor));
    EXPECT_FALSE(descriptor.show_in_inspector);
    auto const values = copy_component_values(source.record(owner).components, descriptor.kind);
    ASSERT_TRUE(values);
    auto const& registry = source.registry();
    auto const  revision = registry.revision();
    auto const  published = registry.revision<TestLinkComponent>(source.handle(owner));
    source.replace(source.record(owner));
    set_component_values(source, owner, descriptor.key, &*values);
    EXPECT_EQ(registry.revision(), revision);
    auto moved = source.record(owner);
    moved.position.x += 1;
    source.replace(moved);
    EXPECT_EQ(registry.revision(), revision + 1);
    EXPECT_EQ(registry.revision<TestLinkComponent>(source.handle(owner)), published);

    auto  invalid = *values;
    auto& link = std::get<TestLinkComponent>(invalid.value);
    link.weight = -1;
    EXPECT_THROW(set_component_values(source, owner, descriptor.key, &invalid), std::invalid_argument);
    link = original;
    link.target = source.next_entity_id;
    EXPECT_THROW(set_component_values(source, owner, descriptor.key, &invalid), std::invalid_argument);
    EXPECT_EQ(source.get<TestLinkComponent>(owner), original);
    EXPECT_EQ(registry.revision(), revision + 1);
    set_component_values(source, owner, descriptor.key, nullptr);
    EXPECT_EQ(source.get<TestLinkComponent>(owner), TestLinkComponent{});
    set_component_values(source, owner, descriptor.key, &*values);
    EXPECT_EQ(source.get<TestLinkComponent>(owner), original);

    auto const wire = encode_native_graph(source);
    auto const dependencies = std::vector{fixture.first_material};
    EXPECT_EQ(entity_asset_references(source.record(owner)), dependencies);
    EXPECT_EQ(graph_asset_references(source), dependencies);
    EXPECT_EQ(inspect_native_graph_references(wire).dependencies, dependencies);
    for (std::string const field : {"test_link", "weight"}) {
        auto malformed = wire;
        ASSERT_NE(malformed.find(field), std::string::npos);
        malformed.replace(malformed.find(field), field.size(), "unsupported");
        EXPECT_THROW(decode_native_graph(malformed), std::invalid_argument);
    }
    auto const copy = duplicate_entity(source, owner);
    auto const copied = source.get<TestLinkComponent>(copy);
    EXPECT_NE(copied.target, target);
    EXPECT_EQ(source.record(copied.target).parent, copy);
    EXPECT_EQ(copied.asset, original.asset);
    EXPECT_TRUE(source.has<RuntimeCache>(owner));
    EXPECT_FALSE(source.has<RuntimeCache>(copy));

    auto const path = session.project()->startup_scene().parent_path() / L"Links.tscene";
    auto const id = session.add_scene(std::move(source), "Links", path);
    session.save(level(id));
    ProjectAuthoringSession reopened;
    reopened.reset(std::make_unique<NativeProject>(fixture.project));
    ASSERT_EQ(reopened.open_scene(path), id);
    auto current = [&]() -> SceneDocument const& { return *reopened.find_scene(id)->document; };
    EXPECT_FALSE(current().has<RuntimeCache>(owner));
    EXPECT_EQ(current().get<TestLinkComponent>(owner), original);
    EXPECT_EQ(current().get<TestLinkComponent>(copy), copied);
    auto const before = current().registry().revision();
    auto       draft = current();
    draft.patch<TestLinkComponent>(owner, [](auto& value) { value.asset = assets::new_asset_id(); });
    EXPECT_THROW(reopened.commit({.scene = id, .document = std::move(draft)}), std::exception);
    EXPECT_FALSE(reopened.dirty(level(id)));
    EXPECT_EQ(current().registry().revision(), before);
    EXPECT_EQ(current().get<TestLinkComponent>(owner), original);
    draft = current();
    edit_entity_component(draft, owner, ComponentOperation::Remove, descriptor.key);
    reopened.commit({.scene = id, .document = std::move(draft)});
    EXPECT_FALSE(current().has<TestLinkComponent>(owner));
    ASSERT_FALSE(reopened.restore(HistoryDirection::Undo, level(id)).documents.empty());
    EXPECT_EQ(current().get<TestLinkComponent>(owner), original);
    ASSERT_FALSE(reopened.restore(HistoryDirection::Redo, level(id)).documents.empty());
    EXPECT_FALSE(current().has<TestLinkComponent>(owner));
    EXPECT_EQ(current().get<TestLinkComponent>(copy), copied);
}

TEST(SceneProjectAuthoringSession, RegisteredNestedComponentReferences) {
    test::TestDirectory     scratch;
    Fixture                 fixture(scratch.path());
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.project));
    auto const    host = session.open_scene(session.project()->startup_scene());
    SceneDocument source;
    auto const    owner = source.insert({.name = "Owner"});
    auto const    target = source.insert({.name = "Target"});
    auto const    other = source.insert({.name = "Other"});
    source.set<TestLinkComponent>(owner, {fixture.first_material, target, 3});
    auto const    id = session.add_scene(std::move(source), "Source");
    SceneDocument middle;
    place_scene_instance(middle, *session.database(), id);
    auto const relay = session.add_scene(std::move(middle), "Relay");
    auto       campus = *session.find_scene(host)->document;
    auto const first = place_scene_instance(campus, *session.database(), relay);
    auto const second = duplicate_entity(campus, first);
    auto const projection = resolve_scene_instances(campus, *session.database());
    auto       member = [&](EntityId placement, EntityId local) {
        for (auto const& origin : projection.origins) {
            if (origin.instance == placement && origin.path.size() == 2 && origin.path.back().entity == local) {
                return origin.entity;
            }
        }
        throw std::runtime_error("Missing nested member");
    };
    auto const a = member(first, owner);
    auto const b = member(second, owner);
    EXPECT_EQ(projection.graph.get<TestLinkComponent>(a).target, member(first, target));
    EXPECT_EQ(projection.graph.get<TestLinkComponent>(b).target, member(second, target));
    auto displayed = campus;
    static_cast<EntityWorld&>(displayed) = projection.graph;
    auto preview = displayed;
    preview.patch<TestLinkComponent>(a, [&](auto& value) { value.target = member(first, other); });
    auto draft = *session.find_scene(relay)->document;
    ASSERT_TRUE(store_source_context_edits(draft, projection, displayed, preview, first, *session.database()));
    auto const projected_source = resolve_scene_instances(draft, *session.database());
    auto const projected_target =
        std::ranges::find_if(projected_source.origins, [&](auto const& origin) { return origin.path.back().entity == other; });
    ASSERT_NE(projected_target, projected_source.origins.end());
    auto const projected_owner =
        std::ranges::find_if(projected_source.origins, [&](auto const& origin) { return origin.path.back().entity == owner; });
    ASSERT_NE(projected_owner, projected_source.origins.end());
    EXPECT_EQ(projected_source.graph.get<TestLinkComponent>(projected_owner->entity).target, projected_target->entity);

    auto edited = projection.graph;
    edited.set<TestLinkComponent>(a, {fixture.second_material, first_inherited_entity_id, 7});
    auto const revision = campus.registry().revision();
    EXPECT_THROW(store_scene_edits(campus, projection, edited), std::invalid_argument);
    EXPECT_EQ(campus.registry().revision(), revision);
    TestLinkComponent const external{fixture.second_material, member(second, other), 7};
    TestLinkComponent const local{fixture.second_material, member(first, other), 7};
    edited.set<TestLinkComponent>(a, external);
    auto invalid_source = displayed;
    invalid_source.set<TestLinkComponent>(a, external);
    EXPECT_THROW(store_source_context_edits(draft, projection, displayed, invalid_source, first, *session.database()),
                 std::invalid_argument);
    edited.remove<TestLinkComponent>(b);
    edited.set<TestLinkComponent>(member(first, target), local);
    ASSERT_TRUE(store_scene_edits(campus, projection, edited));
    auto const dependencies = entity_asset_references(campus.record(first));
    EXPECT_NE(std::ranges::find(dependencies, fixture.second_material), dependencies.end());
    session.commit({.scene = host, .document = campus});
    session.save(level(host));
    ProjectAuthoringSession reopened;
    reopened.reset(std::make_unique<NativeProject>(fixture.project));
    ASSERT_EQ(reopened.open_scene(reopened.project()->startup_scene()), host);
    auto       restored = *reopened.find_scene(host)->document;
    auto const resolved = resolve_scene_instances(restored, *reopened.database());
    EXPECT_EQ(resolved.graph.get<TestLinkComponent>(a), external);
    EXPECT_EQ(resolved.graph.get<TestLinkComponent>(member(first, target)), local);
    EXPECT_FALSE(resolved.graph.has<TestLinkComponent>(b));
    auto invalid = restored;
    invalid.patch<LinkedSceneInstance>(first,
                                       [](auto& link) { link.overrides.front().properties.front().property = "/components/unsupported"; });
    EXPECT_THROW(encode_native_graph(invalid), std::invalid_argument);

    auto const  third = duplicate_entity(restored, first);
    auto const  copied = resolve_scene_instances(restored, *reopened.database());
    auto const* original = scene_origin(resolved, a);
    ASSERT_NE(original, nullptr);
    auto const third_owner =
        std::ranges::find_if(copied.origins, [&](auto const& origin) { return origin.instance == third && origin.path == original->path; });
    ASSERT_NE(third_owner, copied.origins.end());
    EXPECT_EQ(copied.graph.get<TestLinkComponent>(third_owner->entity), external);
    auto const third_added = std::ranges::find_if(
        copied.origins, [&](auto const& origin) { return origin.instance == third && origin.path.back().entity == target; });
    ASSERT_NE(third_added, copied.origins.end());
    auto const* copied_target = scene_origin(copied, copied.graph.get<TestLinkComponent>(third_added->entity).target);
    ASSERT_NE(copied_target, nullptr);
    EXPECT_EQ(copied_target->instance, third);
    EXPECT_EQ(copied_target->path.back().entity, other);
    ASSERT_TRUE(detach_scene_instance(restored, *reopened.database(), first));
    std::size_t links = 0;
    auto const  detached = resolve_scene_instances(restored, *reopened.database());
    detached.graph.each<TestLinkComponent>([&](EntityId entity, auto const& value) {
        if (entity >= first_inherited_entity_id)
            return;
        ++links;
        if (restored.record(entity).name == "Owner") {
            EXPECT_EQ(value, external);
        } else {
            EXPECT_EQ(restored.record(value.target).name, "Other");
            EXPECT_NE(value.target, local.target);
        }
    });
    EXPECT_EQ(links, 2U);
}

TEST(SceneProjectAuthoringSession, UndoProjectOrganizationAfterSave) {
    test::TestDirectory     scratch;
    Fixture                 fixture(scratch.path());
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.project));
    auto const original = fixture.directory / L"Content/Props/Lamp.tscene";
    auto const renamed = original.parent_path() / L"Light.tscene";
    auto const moved = fixture.directory / L"Content/Lighting/Light.tscene";
    auto const source = session.add_scene(create_default_scene(), "Lamp", original);
    auto       room = *session.find_scene(fixture.first_level)->document;
    auto const placement = place_scene_instance(room, *session.database(), source);
    session.commit({.scene = fixture.first_level, .document = std::move(room)});
    session.save_all();
    auto const host = bytes(session.project()->startup_scene());
    session.relocate_scene(source, renamed, "Light");
    session.relocate_content(renamed.parent_path(), moved.parent_path());
    session.set_startup_scene(source);
    session.save_all();
    ASSERT_EQ(NativeProject(fixture.project).startup_scene(), moved);

    auto const changes = session.history(HistoryDirection::Undo, level(source));
    ASSERT_EQ(changes.size(), 3U);
    EXPECT_EQ(changes.front().action, session.preview_restore(HistoryDirection::Undo, level(source)).action);
    EXPECT_TRUE(changes.front().writes_project);
    EXPECT_TRUE(changes.front().label.contains("folder"));
    EXPECT_TRUE(changes[1].label.contains("Rename Scene"));
    EXPECT_NE(changes[0].action, changes[1].action);

    // A folder move used to rewrite the older actions. Undo would jump
    // straight from the startup choice to removing the linked placement.
    session.restore(HistoryDirection::Undo);
    ASSERT_EQ(session.startup_scene(), fixture.first_level);
    auto const change = session.restore(HistoryDirection::Undo);
    ASSERT_EQ(session.find_scene(source)->path, renamed);
    EXPECT_EQ(change.documents, std::vector{level(source)});
    EXPECT_TRUE(change.render_inputs.empty());
    EXPECT_EQ(session.project()->startup_scene(), renamed);
    session.restore(HistoryDirection::Undo, level(source));
    EXPECT_EQ(session.open_scene(original), source);
    EXPECT_EQ(session.find_scene(source)->name, "Lamp");
    EXPECT_EQ(session.find_scene(fixture.first_level)->document->get<LinkedSceneInstance>(placement).source, source);
    EXPECT_EQ(session.unsaved_actions(), 1U);
    session.save_all();
    EXPECT_EQ(bytes(session.project()->startup_scene()), host);

    session.restore(HistoryDirection::Redo, level(source));
    EXPECT_EQ(session.open_scene(renamed), source);
    session.restore(HistoryDirection::Redo);
    EXPECT_EQ(session.open_scene(moved), source);
    session.restore(HistoryDirection::Redo);
    session.save_all();
    ProjectAuthoringSession reopened;
    reopened.reset(std::make_unique<NativeProject>(fixture.project));
    EXPECT_EQ(reopened.project()->startup_scene(), moved);
    EXPECT_EQ(reopened.open_scene(moved), source);
    EXPECT_EQ(reopened.find_scene(source)->name, "Light");
    EXPECT_EQ(reopened.find_scene(fixture.first_level)->document->get<LinkedSceneInstance>(placement).source, source);
    EXPECT_FALSE(reopened.can_undo());
}

TEST(SceneProjectAuthoringSession, FirstSceneSaveKeepsFolderAndPayloadHistory) {
    test::TestDirectory scratch;
    for (bool const elsewhere : {false, true}) {
        SCOPED_TRACE(elsewhere);
        Fixture                 fixture(scratch.path());
        ProjectAuthoringSession session;
        session.reset(std::make_unique<NativeProject>(fixture.project));
        auto const folder = session.project()->startup_scene().parent_path();
        auto const target = folder.parent_path() / L"Campus";
        auto const original = folder / L"Annex.tscene";
        auto const moved = target / original.filename();
        auto const saved = elsewhere ? folder.parent_path() / L"Lighting/Day.tscene" : moved;
        auto const id = session.add_scene(create_default_scene(), "Annex", original);
        auto const before = session.find_scene(id)->document->record_at(0).name;
        rename_camera(session, id, "After edit");
        session.relocate_content(folder, target);
        auto const move = session.preview_restore(HistoryDirection::Undo).action;
        if (elsewhere) {
            // A new destination cannot silently destroy a pending Redo.
            ASSERT_TRUE(session.restore(HistoryDirection::Undo, level(id)).relocation);
            EXPECT_THROW(session.save_scene_as(id, saved), std::invalid_argument);
            EXPECT_EQ(session.preview_restore(HistoryDirection::Redo).action, move);
            EXPECT_EQ(session.find_scene(id)->path, original);
            EXPECT_TRUE(session.dirty(level(id)));
            EXPECT_EQ(session.project()->asset_store().find(id), nullptr);
            ASSERT_TRUE(session.restore(HistoryDirection::Redo, level(id)).relocation);
        }
        ASSERT_EQ(session.save_scene_as(id, saved), id);
        EXPECT_FALSE(session.dirty());
        if (elsewhere) {
            // Moving out of the folder is a distinct change of location.
            ASSERT_TRUE(session.restore(HistoryDirection::Undo, level(id)).relocation);
            EXPECT_EQ(session.find_scene(id)->path, moved);
        }
        EXPECT_EQ(session.preview_restore(HistoryDirection::Undo).action, move);
        ASSERT_TRUE(session.restore(HistoryDirection::Undo, level(id)).relocation);
        EXPECT_EQ(session.find_scene(id)->path, original);
        session.restore(HistoryDirection::Undo, level(id));
        EXPECT_EQ(session.find_scene(id)->document->record_at(0).name, before);
        // Saving the old camera must not send the Scene back to Campus.
        EXPECT_EQ(session.database()->find(id)->folder, session.project()->asset_store().asset_folder(folder));
        session.save_all();
        EXPECT_EQ(NativeProject(fixture.project).read_scene(original).id, id);
        session.restore(HistoryDirection::Redo, level(id));
        session.restore(HistoryDirection::Redo, level(id));
        if (elsewhere) {
            session.restore(HistoryDirection::Redo, level(id));
        }
        session.save_all();
        auto const reopened = NativeProject(fixture.project).read_scene(saved);
        EXPECT_EQ(reopened.id, id);
        EXPECT_EQ(reopened.get<assets::SceneAsset>()->graph.record_at(0).name, "After edit");
    }
}

TEST(SceneProjectAuthoringSession, MoveDirtyFolderRejectsOccupiedUndoAndKeepsEarlierEdits) {
    test::TestDirectory     scratch;
    Fixture                 fixture(scratch.path());
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.project));
    auto const id = fixture.first_level;
    auto const original = session.project()->startup_scene();
    auto const folder = original.parent_path();
    auto const target = folder.parent_path() / L"Campus";
    auto const moved = target / original.filename();
    auto const saved = bytes(original);
    rename_camera(session, id, "Unsaved camera");
    auto stale = session.freeze_save();
    session.relocate_content(folder, target);
    EXPECT_THROW(static_cast<void>(session.stage_save(std::move(stale))), std::logic_error);
    EXPECT_EQ(bytes(moved), saved);
    EXPECT_EQ(session.unsaved_actions(), 1U);
    roughness(session, fixture.second_material, "0.62");
    auto const action = session.preview_restore(HistoryDirection::Undo, level(id)).action;
    EXPECT_NE(action, session.preview_restore(HistoryDirection::Undo).action);

    // Another item now occupies the old path. Undo must leave both in place
    // and still be retryable after the conflict is resolved.
    fs::create_directories(folder);
    std::ofstream(folder / "external.txt") << "owned elsewhere";
    EXPECT_THROW(session.restore(HistoryDirection::Undo, level(id)), std::invalid_argument);
    EXPECT_EQ(session.preview_restore(HistoryDirection::Undo, level(id)).action, action);
    EXPECT_EQ(session.find_scene(id)->path, moved);
    EXPECT_EQ(bytes(moved), saved);
    EXPECT_TRUE(fs::exists(folder / "external.txt"));
    fs::rename(folder, folder.parent_path() / "Elsewhere");
    session.restore(HistoryDirection::Undo, level(id));
    EXPECT_EQ(session.find_scene(id)->path, original);
    EXPECT_EQ(session.find_scene(id)->document->record_at(0).name, "Unsaved camera");
    EXPECT_EQ(session.unsaved_actions(), 2U);
    session.restore(HistoryDirection::Undo, level(id));
    EXPECT_FALSE(session.dirty(level(id)));
    EXPECT_TRUE(session.dirty(asset(fixture.second_material)));
    session.restore(HistoryDirection::Redo, level(id));
    session.restore(HistoryDirection::Redo, level(id));
    session.save(level(id));
    EXPECT_EQ(NativeProject(fixture.project).read_scene(moved).get<assets::SceneAsset>()->graph.record_at(0).name, "Unsaved camera");
    EXPECT_TRUE(session.dirty(asset(fixture.second_material)));
}

TEST(SceneProjectAuthoringSession, ScopedUndoCannotCarryALaterFileMoveWithItsFolder) {
    test::TestDirectory     scratch;
    Fixture                 fixture(scratch.path());
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.project));
    auto const folder = session.project()->startup_scene().parent_path();
    auto const target = folder.parent_path() / L"Campus";
    auto const file = folder.parent_path() / L"Notes.txt";
    fs::create_directories(folder);
    std::ofstream(file) << "independent";
    session.relocate_content(folder, target);
    session.relocate_content(file, target / file.filename());
    auto const key = level(fixture.first_level);
    // The second move has no asset ID. Skipping it would move Notes.txt
    // again, and leave the newer history entry pointing into a missing folder.
    EXPECT_FALSE(session.can_restore(HistoryDirection::Undo, key));
    EXPECT_FALSE(session.preview_restore(HistoryDirection::Undo, key).conflict.empty());
    EXPECT_FALSE(session.restore(HistoryDirection::Undo, key).catalog_changed);
    EXPECT_TRUE(fs::exists(target / file.filename()));
    ASSERT_TRUE(session.restore(HistoryDirection::Undo).catalog_changed);
    EXPECT_TRUE(fs::exists(file));
    ASSERT_TRUE(session.restore(HistoryDirection::Undo, key).catalog_changed);
    EXPECT_EQ(session.project()->startup_scene().parent_path(), folder);
    EXPECT_TRUE(fs::exists(file));
}

TEST(SceneProjectAuthoringSession, RestoreFolderAndLaterDraftInDependencyOrder) {
    test::TestDirectory     scratch;
    Fixture                 fixture(scratch.path());
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.project));
    auto const folder = session.project()->startup_scene().parent_path();
    auto const target = folder.parent_path() / L"Campus";
    auto const scene = target / L"Annex.tscene";
    auto const first = level(fixture.first_level);
    session.relocate_content(folder, target);
    auto const annex = session.add_scene(create_default_scene(), "Annex", scene);
    EXPECT_FALSE(session.can_restore(HistoryDirection::Undo, first));
    EXPECT_FALSE(session.preview_restore(HistoryDirection::Undo, first).conflict.empty());
    session.restore(HistoryDirection::Undo, level(annex));
    ASSERT_FALSE(session.find_scene(annex));
    // The creation still needs its destination for Redo, but the removed
    // draft is no longer an additional participant in the folder move.
    ASSERT_TRUE(session.restore(HistoryDirection::Undo, first).catalog_changed);
    EXPECT_EQ(session.project()->startup_scene().parent_path(), folder);
    EXPECT_FALSE(session.can_restore(HistoryDirection::Redo, level(annex)));
    EXPECT_TRUE(session.restore(HistoryDirection::Redo, level(annex)).documents.empty());
    ASSERT_TRUE(session.restore(HistoryDirection::Redo, first).catalog_changed);
    session.restore(HistoryDirection::Redo, level(annex));
    session.save_all();
    ProjectAuthoringSession reopened;
    reopened.reset(std::make_unique<NativeProject>(fixture.project));
    EXPECT_EQ(reopened.open_scene(scene), annex);

    // Undo now removes the draft but the saved Annex still occupies Campus.
    // The preview should identify the blocker before the writer is requested.
    session.restore(HistoryDirection::Undo, level(annex));
    auto const blocked = session.preview_restore(HistoryDirection::Undo, first);
    EXPECT_TRUE(blocked.conflict.contains("Annex"));
    EXPECT_FALSE(session.can_restore(HistoryDirection::Undo, first));
    EXPECT_FALSE(session.restore(HistoryDirection::Undo, first).catalog_changed);
    EXPECT_EQ(NativeProject(fixture.project).read_scene(scene).id, annex);
    session.save_all();
    ASSERT_TRUE(session.restore(HistoryDirection::Undo, first).catalog_changed);
    EXPECT_EQ(NativeProject(fixture.project).startup_scene().parent_path(), folder);
}

TEST(SceneProjectAuthoringSession, SourceRenameTracksIdentityAcrossUndoAndRedo) {
    test::TestDirectory     scratch;
    Fixture                 fixture(scratch.path());
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.project));
    auto const original = fixture.directory / L"Content/Mask.png";
    auto const renamed = fixture.directory / L"Content/Cutout.png";
    fs::create_directories(original.parent_path());
    platform::write_png(original, 4, 4, std::vector<std::uint8_t>(64, 255));
    auto       catalog = std::make_shared<assets::AssetDatabase>(*session.database());
    auto const texture =
        assets::apply_native_import(*catalog, assets::read_native_import(original, assets::AssetKind::Texture2D), {}).asset;
    session.commit({.database = std::move(catalog)});
    session.save_all();
    session.relocate_content(original, renamed);
    auto const check = [&](fs::path const& path) {
        EXPECT_TRUE(fs::exists(path));
        EXPECT_EQ(session.database()->find(texture)->source, path);
        auto const saved = NativeProject(fixture.project).asset_store().load(texture);
        EXPECT_EQ(saved.source, path);
        ASSERT_TRUE(saved.import_provenance);
        EXPECT_EQ(saved.import_provenance->original_source, path);
        EXPECT_FALSE(session.dirty());
    };
    check(renamed);
    fs::rename(renamed, fixture.directory / L"Retained.png");
    std::ofstream(renamed) << "replacement";
    EXPECT_THROW(session.restore(HistoryDirection::Undo, asset(texture)), std::invalid_argument);
    EXPECT_FALSE(fs::exists(original));
    fs::rename(renamed, fixture.directory / L"Replacement.png");
    fs::rename(fixture.directory / L"Retained.png", renamed);
    session.restore(HistoryDirection::Undo, asset(texture));
    check(original);
    session.restore(HistoryDirection::Redo, asset(texture));
    check(renamed);
}

TEST(SceneProjectAuthoringSession, CreateAndLinkScenes) {
    test::TestDirectory scratch;
    auto const          descriptor = scratch.path() / L"Campus.tproject";
    create_native_project(descriptor, "Campus");
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(descriptor));
    auto const campus = session.open_scene(session.project()->startup_scene());
    ASSERT_TRUE(session.is_scene(campus));
    SceneDocument lamp;
    auto const    bulb = allocate_entity_id(lamp);
    lamp.insert({.name = "Bulb", .position = {0, 2, 0}, .id = bulb});
    lamp.set<LightComponent>(bulb, {.kind = LightKind::Point, .properties = {.intensity = 120}});
    auto const source = session.add_scene(std::move(lamp), "Streetlamp", scratch.path() / L"Content/Scenes/Streetlamp.tscene");
    auto       campus_draft = *session.find_scene(campus)->document;
    auto const first = place_scene_instance(campus_draft, *session.database(), source, {5, 0, 0});
    auto const second = place_scene_instance(campus_draft, *session.database(), source, {-5, 0, 0});
    session.commit({.scene = campus, .document = campus_draft});
    session.save(level(campus));
    EXPECT_FALSE(session.dirty(level(source)));
    auto const host_path = session.project()->startup_scene();
    auto const host_bytes = bytes(host_path);
    auto const projection = resolve_scene_instances(campus_draft, *session.database());
    auto const first_member = std::ranges::find(projection.origins, first, &SceneEntityOrigin::instance)->entity;
    auto const second_member = std::ranges::find(projection.origins, second, &SceneEntityOrigin::instance)->entity;
    EXPECT_NE(first, first_member);
    EXPECT_NE(second, second_member);

    auto displayed = campus_draft;
    static_cast<EntityWorld&>(displayed) = projection.graph;
    auto preview = displayed;
    set_world_position(preview, first_member, {5, 3, 0});
    auto source_draft = *session.find_scene(source)->document;
    ASSERT_TRUE(store_source_context_edits(source_draft, projection, displayed, preview, first, *session.database()));
    session.commit({.scene = source, .document = std::move(source_draft)});
    EXPECT_FLOAT_EQ(session.find_scene(source)->document->record(bulb).position.y, 3);
    EXPECT_FALSE(session.dirty(level(campus)));
    ASSERT_FALSE(session.restore(HistoryDirection::Undo, level(source)).documents.empty());
    EXPECT_FLOAT_EQ(session.find_scene(source)->document->record(bulb).position.y, 2);
    ASSERT_FALSE(session.restore(HistoryDirection::Redo, level(source)).documents.empty());
    session.save(level(source));
    EXPECT_EQ(bytes(host_path), host_bytes);
    auto const             linked = resolve_scene_instances(*session.find_scene(campus)->document, *session.database());
    EntityTransforms const transforms(linked.graph);
    EXPECT_FLOAT_EQ(transforms.position(*transforms.index(first_member)).x, 5);
    EXPECT_FLOAT_EQ(transforms.position(*transforms.index(second_member)).x, -5);
    EXPECT_FLOAT_EQ(transforms.position(*transforms.index(first_member)).y, 3);
    EXPECT_FLOAT_EQ(transforms.position(*transforms.index(second_member)).y, 3);
}

TEST(SceneProjectAuthoringSession, PropertyOnlySaveRequiresTheInheritedComponent) {
    test::TestDirectory     scratch;
    Fixture                 fixture(scratch.path());
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.project));
    auto const    host = session.open_scene(session.project()->startup_scene());
    SceneDocument lamp;
    auto const    bulb = lamp.insert({.name = "Bulb"});
    auto const    source = session.add_scene(lamp, "Lamp", fixture.directory / L"Content/Scenes/Lamp.tscene");
    auto          room = *session.find_scene(host)->document;
    auto const    left = place_scene_instance(room, *session.database(), source);
    auto const    right = place_scene_instance(room, *session.database(), source);
    session.commit({.scene = host, .document = room});
    session.save_all();
    auto const original = bytes(session.project()->startup_scene());

    // Both members already exist on disk, but the property being overridden
    // belongs to a component still present only in the working source.
    lamp.set<LightComponent>(bulb, {.kind = LightKind::Point, .properties = {.intensity = 120}});
    session.commit({.scene = source, .document = std::move(lamp)});
    auto const projection = resolve_scene_instances(room, *session.database());
    auto const first = std::ranges::find(projection.origins, left, &SceneEntityOrigin::instance)->entity;
    auto const second = std::ranges::find(projection.origins, right, &SceneEntityOrigin::instance)->entity;
    auto       edited = projection.graph;
    edited.patch<LightComponent>(first, [](auto& light) { light.properties.intensity = 320; });
    ASSERT_TRUE(store_scene_edits(static_cast<EntityWorld&>(room), projection, edited));
    ASSERT_TRUE(room.bindings.empty());
    session.commit({.scene = host, .document = std::move(room)});
    EXPECT_THROW(session.save(level(host)), std::invalid_argument);
    EXPECT_TRUE(session.dirty(level(host)));
    EXPECT_TRUE(session.dirty(level(source)));
    EXPECT_EQ(bytes(session.project()->startup_scene()), original);

    session.save_all();
    ProjectAuthoringSession reopened;
    reopened.reset(std::make_unique<NativeProject>(fixture.project));
    ASSERT_EQ(reopened.open_scene(reopened.project()->startup_scene()), host);
    auto const resolved = resolve_scene_instances(*reopened.find_scene(host)->document, *reopened.database());
    EXPECT_TRUE(resolved.unresolved.empty());
    EXPECT_FLOAT_EQ(resolved.graph.get<LightComponent>(first).properties.intensity, 320);
    EXPECT_FLOAT_EQ(resolved.graph.get<LightComponent>(second).properties.intensity, 120);

    // The old Light override is now dormant. It must not hide a second,
    // live Camera override becoming dormant on the very same member.
    auto alternative = *session.find_scene(source)->document;
    ASSERT_TRUE(alternative.remove<LightComponent>(bulb));
    alternative.set<CameraComponent>(bulb, {.vertical_fov_degrees = 45});
    session.commit({.scene = source, .document = std::move(alternative)});
    auto       camera_room = *session.find_scene(host)->document;
    auto const cameras = resolve_scene_instances(camera_room, *session.database());
    ASSERT_EQ(cameras.unresolved.size(), 1U);
    auto adjusted = cameras.graph;
    adjusted.patch<CameraComponent>(first, [](auto& camera) { camera.vertical_fov_degrees = 75; });
    ASSERT_TRUE(store_scene_edits(static_cast<EntityWorld&>(camera_room), cameras, adjusted));
    session.commit({.scene = host, .document = std::move(camera_room)});
    auto const baseline = bytes(session.project()->startup_scene());
    EXPECT_THROW(session.save(level(host)), std::invalid_argument);
    EXPECT_EQ(bytes(session.project()->startup_scene()), baseline);
    session.save_all();
    ProjectAuthoringSession saved;
    saved.reset(std::make_unique<NativeProject>(fixture.project));
    ASSERT_EQ(saved.open_scene(saved.project()->startup_scene()), host);
    auto const updated = resolve_scene_instances(*saved.find_scene(host)->document, *saved.database());
    EXPECT_EQ(updated.unresolved, cameras.unresolved);
    EXPECT_FLOAT_EQ(updated.graph.get<CameraComponent>(first).vertical_fov_degrees, 75);
    EXPECT_FLOAT_EQ(updated.graph.get<CameraComponent>(second).vertical_fov_degrees, 45);
}

TEST(SceneProjectAuthoringSession, DraftInSecondaryContentRoot) {
    tajs::test::TestDirectory temp;
    auto const                project = temp.path() / L"Draft.tproject";
    create_native_project(project, "Draft", ProjectContentLayout{.content_roots = {L"Game", L"Art"}});
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(project));
    auto const  id = session.add_scene(create_default_scene(), "Lamp");
    auto const* record = session.database()->find(id);
    ASSERT_NE(record, nullptr);
    ASSERT_EQ(record->kind(), assets::AssetKind::Scene);
    EXPECT_EQ(session.find_scene(id)->document.get(), &record->get<assets::SceneAsset>()->graph);
    auto const target = temp.path() / L"Art/Props/Lamp.tscene";
    auto const reserved = session.add_scene({}, "Other", temp.path() / L"Art/Props/Other.tscene");
    auto const original = session.find_scene(id)->path;
    EXPECT_THROW(static_cast<void>(session.save_scene_as(id, session.find_scene(reserved)->path)), std::invalid_argument);
    EXPECT_EQ(session.find_scene(id)->path, original);
    EXPECT_EQ(session.save_scene_as(id, target), id);
    EXPECT_EQ(session.find_scene(id)->path, target);
    EXPECT_FALSE(fs::exists(session.find_scene(reserved)->path));
    NativeProject reopened(project);
    EXPECT_EQ(reopened.read_scene(target).id, id);
    EXPECT_EQ(session.database()->find(id)->folder, reopened.asset_store().asset_folder(target.parent_path()));
}

TEST(SceneProjectAuthoringSession, FirstProjectSaveHistory) {
    tajs::test::TestDirectory temp;
    first_project_save_history(temp.path());
}

TEST(SceneProjectAuthoringSession, DependencyAndDiscard) {
    tajs::test::TestDirectory temp;
    dependency_and_discard(temp.path());
}

TEST(SceneProjectAuthoringSession, RefreshExternalDocuments) {
    tajs::test::TestDirectory temp;
    refresh_external_documents(temp.path());
}

TEST(SceneProjectAuthoringSession, QueuedSaveAllAfterUndoUsesTheBaselineThatReachedDisk) {
    test::TestDirectory     scratch;
    Fixture                 fixture(scratch.path());
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.project));
    auto const key = asset(fixture.first_material);
    auto const original = saved_roughness(fixture, fixture.first_material);
    auto const untouched = saved_roughness(fixture, fixture.second_material);
    roughness(session, fixture.first_material, "0.31");
    auto first = session.freeze_save();
    session.restore(HistoryDirection::Undo, key);
    ASSERT_FALSE(session.dirty());
    // At request time there are no dirty documents. The preceding save
    // will make the Undo a real change relative to the durable state.
    auto second = session.freeze_save(first.ticket());
    auto out_of_order = second;
    EXPECT_THROW(static_cast<void>(session.stage_save(std::move(out_of_order))), std::logic_error);
    roughness(session, fixture.second_material, "0.72");
    auto writer = session.stage_save(std::move(first));
    auto receipt = writer.save(key);
    session.accept_save(std::move(writer), receipt);
    EXPECT_FLOAT_EQ(saved_roughness(fixture, fixture.first_material), .31F);
    EXPECT_TRUE(session.dirty(key));
    auto next = session.stage_save(std::move(second));
    auto saved = next.save_all();
    session.accept_save(std::move(next), saved);
    EXPECT_FLOAT_EQ(saved_roughness(fixture, fixture.first_material), original);
    EXPECT_FALSE(session.dirty(key));
    EXPECT_TRUE(session.dirty(asset(fixture.second_material)));
    EXPECT_FLOAT_EQ(saved_roughness(fixture, fixture.second_material), untouched);
    EXPECT_FLOAT_EQ(session.database()->find(fixture.second_material)->get<assets::MaterialAsset>()->surface.roughness, .72F);
    EXPECT_EQ(session.unsaved_actions(), 1U);
}

TEST(SceneProjectAuthoringSession, FrozenSaveCannotOverwriteANewerCommit) {
    test::TestDirectory     scratch;
    Fixture                 fixture(scratch.path());
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.project));
    auto const key = asset(fixture.first_material);
    roughness(session, fixture.first_material, "0.31");
    auto delayed = session.freeze_save();
    roughness(session, fixture.first_material, "0.72");
    session.save(key);
    EXPECT_THROW(session.stage_save(std::move(delayed)).save(key), std::logic_error);
    EXPECT_FLOAT_EQ(saved_roughness(fixture, fixture.first_material), .72F);
}

TEST(SceneProjectAuthoringSession, LateSaveReceiptCannotRewindAnotherDocument) {
    test::TestDirectory     scratch;
    Fixture                 fixture(scratch.path());
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.project));
    roughness(session, fixture.first_material, "0.31");
    auto old = session.stage_save();
    auto receipt = old.save(asset(fixture.first_material));
    roughness(session, fixture.second_material, "0.72");
    session.save(asset(fixture.second_material));
    EXPECT_THROW(session.accept_save(std::move(old), receipt), std::logic_error);
    EXPECT_FALSE(session.dirty(asset(fixture.second_material)));
    EXPECT_FLOAT_EQ(saved_roughness(fixture, fixture.second_material), .72F);
}

TEST(SceneProjectAuthoringSession, ReopeningSameProjectInvalidatesInFlightSave) {
    test::TestDirectory     scratch;
    Fixture                 fixture(scratch.path());
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.project));
    roughness(session, fixture.first_material, "0.31");
    auto old = session.stage_save();
    auto receipt = old.save(asset(fixture.first_material));
    session.reset(std::make_unique<NativeProject>(fixture.project));
    roughness(session, fixture.first_material, "0.72");
    session.save(asset(fixture.first_material));
    EXPECT_THROW(session.accept_save(std::move(old), receipt), std::logic_error);
    EXPECT_FALSE(session.dirty(asset(fixture.first_material)));
    EXPECT_FLOAT_EQ(saved_roughness(fixture, fixture.first_material), .72F);
}

TEST(SceneProjectAuthoringSession, ConcurrentSave) {
    tajs::test::TestDirectory temp;
    concurrent_save(temp.path());
}

TEST(SceneProjectAuthoringSession, AuthoringValidationIsIndependentOfRenderPayloads) {
    authoring_validation_is_independent_of_render_payloads();
}

TEST(SceneProjectAuthoringSession, SavedLevelsProtectMaterialCompatibility) {
    tajs::test::TestDirectory temp;
    saved_levels_protect_material_compatibility(temp.path());
}

TEST(SceneProjectAuthoringSession, MetallicRoughnessRecipeEditHistoryAndPlayIsolation) {
    using namespace assets;
    using enum RoughnessChannel;
    test::TestDirectory     scratch;
    Fixture                 fixture(scratch.path());
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.project));
    auto const id = session.open_scene(session.project()->startup_scene());
    auto       document = *session.find_scene(id)->document;
    auto       catalog = std::make_shared<AssetDatabase>(*session.database());

    auto const imported_texel = [&](AssetDatabase& draft, char const* file, std::uint8_t code, AssetId existing = {}) {
        auto const                path = fixture.directory / file;
        std::vector<std::uint8_t> pixels(4U * 4U * 4U, 255U);
        for (std::size_t i = 0U; i < pixels.size(); i += 4U)
            pixels[i] = code;
        platform::write_png(path, 4U, 4U, std::move(pixels));
        return apply_native_import(draft, read_native_import(path, AssetKind::Texture2D), {.existing = existing, .refresh = bool(existing)})
            .asset;
    };
    auto const                gloss = imported_texel(*catalog, "Gloss.png", 191U);
    auto const                metallic = imported_texel(*catalog, "Metallic.png", 83U);
    auto const                instance = catalog->create("Inherited recipe", MaterialInstanceAsset{.parent = fixture.first_material});
    AssetTextureBinding const binding{
        .texture = gloss, .metallic_roughness = MetallicRoughnessExpression{.channels = {Red, Red, true}, .metallic_texture = metallic}};
    ASSERT_TRUE(apply_asset_edit(*catalog, {.operation = AssetOperation::SetMaterialTexture,
                                            .asset = fixture.first_material,
                                            .property = "metallic_roughness_texture",
                                            .texture = binding})
                    .changed);
    ASSERT_TRUE(
        apply_asset_edit(*catalog,
                         {.operation = AssetOperation::SetMaterialParameter, .asset = instance, .property = "metallic", .value = "0.5"})
            .changed);
    auto const receiver_mesh = catalog->duplicate(engine_primitive_id(PrimitiveKind::Box), "Receiver mesh");
    auto const unrelated_mesh = catalog->duplicate(engine_primitive_id(PrimitiveKind::Sphere), "Unrelated mesh");
    auto const receiver = place_mesh(document, receiver_mesh, "Receiver");
    auto const unrelated = place_mesh(document, unrelated_mesh, "Unrelated");
    auto const slot = std::string(catalog->find(receiver_mesh)->get<StaticMeshAsset>()->slots.front().identifier());
    set_material_slot(document, receiver, slot, instance);
    session.commit({.scene = id, .document = std::move(document), .database = std::move(catalog)});
    session.save_all();

    auto const extract = [&](ProjectAuthoringSession const& project) {
        return extract_render_world(*project.find_scene(id)->document, *project.database());
    };
    auto const row = [](RenderWorldSnapshot const& world, EntityId entity) -> EvaluatedStaticMeshSection const& {
        auto const found = std::ranges::find(world.sections, entity, &EvaluatedStaticMeshSection::id);
        expect(found != world.sections.end(), "Expected authored receiver in the render snapshot.");
        return *found;
    };
    auto const texels = [&](RenderWorldSnapshot const& world) {
        auto const& material = row(world, receiver).material;
        EXPECT_FLOAT_EQ(material.metallic, .5F);
        auto const& input = material.metallic_roughness_texture.image;
        expect(bool(input), "The inherited recipe needs a cooked image.");
        auto const  decoded = platform::decode_texture_image(input->bytes());
        auto const& second = material.metallic_texture.image;
        auto const  metal = second ? platform::decode_texture_image(second->bytes()).pixels.at(2U) : decoded.pixels.at(2U);
        return std::array{decoded.pixels.at(1U), metal};
    };
    auto const           baseline = extract(session);
    auto const           old_gloss = session.database()->find(gloss)->get<Texture2DAsset>()->image;
    auto const           receiver_record = *session.database()->find(receiver_mesh);
    auto const           unrelated_record = *session.database()->find(unrelated_mesh);
    auto const           scene_record = *session.database()->find(id);
    runtime::PlaySession play(*session.find_scene(id)->document, *session.database());
    ASSERT_EQ(texels(baseline), (std::array<std::uint8_t, 2>{64, 83}));
    ASSERT_EQ(texels(play.world()), texels(baseline));

    auto next = std::make_shared<AssetDatabase>(*session.database());
    ASSERT_TRUE(apply_asset_edit(*next, {.operation = AssetOperation::SetTextureCompression, .asset = gloss, .value = "bc7"}).changed);
    auto const format_edit = session.commit({.database = std::move(next)});
    EXPECT_EQ(format_edit.render_inputs, std::vector{asset(gloss)});
    EXPECT_EQ(format_edit.documents, std::vector{asset(gloss)});
    EXPECT_EQ(session.database()->find(gloss)->get<Texture2DAsset>()->image, old_gloss);
    auto const formatted = extract(session);
    EXPECT_FALSE(row(baseline, receiver).material.metallic_texture.image);
    ASSERT_TRUE(row(formatted, receiver).material.metallic_texture.image);
    EXPECT_EQ(texels(formatted), texels(baseline));
    EXPECT_EQ(row(formatted, receiver).material.metallic_roughness_texture.compression, TextureCompression::BC7);

    next = std::make_shared<AssetDatabase>(*session.database());
    ASSERT_EQ(imported_texel(*next, "Metallic.png", 201U, metallic), metallic);
    auto const source_edit = session.commit({.database = std::move(next)});
    EXPECT_EQ(source_edit.render_inputs, std::vector{asset(metallic)});
    EXPECT_EQ(source_edit.documents, std::vector{asset(metallic)});
    auto const edited = extract(session);
    EXPECT_EQ(texels(edited), (std::array<std::uint8_t, 2>{64, 201}));
    EXPECT_EQ(row(edited, receiver).material.metallic_roughness_texture.image,
              row(formatted, receiver).material.metallic_roughness_texture.image);
    EXPECT_NE(row(edited, receiver).material.metallic_texture.image, row(formatted, receiver).material.metallic_texture.image);
    EXPECT_EQ(row(edited, receiver).mesh, row(baseline, receiver).mesh);
    EXPECT_EQ(row(edited, unrelated).mesh, row(baseline, unrelated).mesh);
    EXPECT_TRUE(session.database()->find(receiver_mesh)->shares_payload(receiver_record));
    EXPECT_TRUE(session.database()->find(unrelated_mesh)->shares_payload(unrelated_record));
    EXPECT_TRUE(session.database()->find(id)->shares_payload(scene_record));
    play.advance(std::chrono::milliseconds(20));
    EXPECT_EQ(texels(play.world()), texels(baseline));
    EXPECT_EQ(row(play.world(), receiver).material.metallic_roughness_texture.compression, TextureCompression::None);
    runtime::PlaySession fresh_play(*session.find_scene(id)->document, *session.database());
    EXPECT_EQ(texels(fresh_play.world()), texels(edited));

    EXPECT_EQ(session.restore(HistoryDirection::Undo).render_inputs, std::vector{asset(metallic)});
    EXPECT_EQ(texels(extract(session)), texels(baseline));
    EXPECT_EQ(session.restore(HistoryDirection::Undo).render_inputs, std::vector{asset(gloss)});
    EXPECT_EQ(row(extract(session), receiver).material.metallic_roughness_texture.compression, TextureCompression::None);
    EXPECT_EQ(session.restore(HistoryDirection::Redo).render_inputs, std::vector{asset(gloss)});
    EXPECT_EQ(session.restore(HistoryDirection::Redo).render_inputs, std::vector{asset(metallic)});
    EXPECT_EQ(texels(extract(session)), texels(edited));
    session.save_all();

    ProjectAuthoringSession reopened;
    reopened.reset(std::make_unique<NativeProject>(fixture.project));
    ASSERT_EQ(reopened.open_scene(reopened.project()->startup_scene()), id);
    auto const loaded = extract(reopened);
    EXPECT_EQ(texels(loaded), texels(edited));
    EXPECT_EQ(row(loaded, receiver).material.metallic_roughness_texture.compression, TextureCompression::BC7);
    EXPECT_EQ(reopened.database()->find(receiver_mesh)->revision, receiver_record.revision);
    EXPECT_EQ(reopened.database()->find(unrelated_mesh)->revision, unrelated_record.revision);
    EXPECT_EQ(reopened.database()->find(id)->revision, scene_record.revision);
}

TEST(SceneProjectAuthoringSession, OutdoorAtmosphereUndoAndReopen) {
    test::TestDirectory     scratch;
    Fixture                 fixture(scratch.path());
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.project));
    auto const id = session.open_scene(session.project()->startup_scene());
    auto       document = *session.find_scene(id)->document;
    auto       assets = *session.database();
    auto const environment = create_entity(document, assets, EntityTemplate::Environment, {});
    document.active_environment = environment;
    session.commit({.scene = id, .document = document});

    auto const original = document.get<Environment>(environment);
    ASSERT_TRUE(apply_property_edit(document, {environment, "environment.aerial_strength", "2.5"}));
    ASSERT_TRUE(apply_property_edit(document, {environment, "environment.fog_density", "0.03"}));
    ASSERT_TRUE(apply_property_edit(document, {environment, "environment.fog_base_height", "-5 m"}));
    ASSERT_TRUE(apply_property_edit(document, {environment, "environment.fog_height_falloff", "8 m"}));
    ASSERT_TRUE(apply_property_edit(document, {environment, "environment.fog_range", "1.5 km"}));
    auto const authored = document.get<Environment>(environment);
    EXPECT_THROW(apply_property_edit(document, {environment, "environment.fog_height_falloff", "0 m"}), std::runtime_error);
    EXPECT_EQ(document.get<Environment>(environment), authored);
    session.commit({.scene = id, .document = std::move(document)});
    session.restore(HistoryDirection::Undo);
    EXPECT_EQ(session.find_scene(id)->document->get<Environment>(environment), original);
    session.restore(HistoryDirection::Redo);
    EXPECT_EQ(session.find_scene(id)->document->get<Environment>(environment), authored);
    session.save(level(id));

    NativeProject reopened(fixture.project);
    auto const    saved = reopened.read_scene(reopened.startup_scene());
    EXPECT_EQ(saved.get<assets::SceneAsset>()->graph.get<Environment>(environment), authored);
}
