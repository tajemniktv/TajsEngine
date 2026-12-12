#include "tests/support/environment.h"
#include "engine/scene/authoring.h"
#include "engine/scene/composition.h"
#include "engine/assets/engine_content.h"
#include "engine/platform/png.h"
#include "engine/project/project_authoring_session.h"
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
        create_native_project(project, "Documents", {.id = first_level, .name = "Main", .document = create_default_level()}, catalog);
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

DocumentKey level(assets::AssetId id) { return {DocumentKind::Level, id}; }
DocumentKey asset(assets::AssetId id) { return {DocumentKind::Asset, id}; }

void rename_camera(ProjectAuthoringSession& session, assets::AssetId id, std::string_view name) {
    auto document = *session.find_level(id)->document;
    set_entity_name(document, document.active_camera, name);
    session.commit({.level = id, .document = std::move(document)});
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

    auto const id = session.open_level(session.project()->startup_level());
    auto const saved_level = session.find_level(id)->saved->contents;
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
               session.project()->read_level(session.project()->startup_level()).contents == saved_level,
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
           "Undo restores a discarded settings draft independently of Level drafts.");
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
    auto const first = session.open_level(session.project()->startup_level());
    expect(first == fixture.first_level, "Project creation preserves a supplied startup Level ID.");
    auto const path = session.project()->levels_directory() / L"Second.tlevel";
    auto const second = session.add_level(create_default_level(), "Second", path);
    expect(session.dirty(level(second)), "A new native Level requires its first save even before property edits.");
    auto const original_first = session.find_level(first)->saved->contents;
    auto const original_second_material = saved_roughness(fixture, fixture.second_material);
    rename_camera(session, first, "Unsaved first Level");
    roughness(session, fixture.second_material, "0.37");
    roughness(session, fixture.first_material, "0.82");
    auto const save_material = session.save(asset(fixture.first_material));
    expect(save_material.documents == std::vector{asset(fixture.first_material)} && !session.dirty(asset(fixture.first_material)) &&
               session.dirty(asset(fixture.second_material)) && session.dirty(level(first)) && session.dirty(level(second)),
           "Save Material advances only its saved baseline.");
    expect(std::abs(saved_roughness(fixture, fixture.first_material) - .82F) < .0001F &&
               saved_roughness(fixture, fixture.second_material) == original_second_material &&
               session.project()->read_level(session.project()->startup_level()).contents == original_first && !fs::exists(path),
           "Save Material publishes exactly its requested file to disk.");

    auto const undo_material = session.restore(HistoryDirection::Undo);
    expect(undo_material.documents == std::vector{asset(fixture.first_material)} && session.dirty(level(first)) &&
               session.find_level(first)->document->record_at(0).name == "Unsaved first Level",
           "Material Undo affects only the Material even when unrelated Level drafts are loaded.");
    session.restore(HistoryDirection::Redo);
    auto const save_level = session.save(level(second));
    expect(save_level.documents == std::vector{level(second)} && session.project()->read_level(path).level.id == second &&
               session.dirty(level(first)) && session.dirty(asset(fixture.second_material)),
           "First Level save preserves its draft identity and leaves unrelated edits dirty.");

    rename_camera(session, second, "Unsaved second Level");
    auto const moved = session.project()->levels_directory() / L"Renamed.tlevel";
    expect(session.relocate_level(second, moved, "Renamed") == second && !fs::exists(path) && session.open_level(moved) == second &&
               session.dirty(level(second)) && session.find_level(second)->document->record_at(0).name == "Unsaved second Level",
           "Rename keeps the registered identity and its dirty draft.");
    auto const fork_path = session.project()->levels_directory() / L"Fork.tlevel";
    auto const fork = session.save_level_as(second, fork_path);
    expect(fork != second && session.project()->read_level(fork_path).level.id == fork && session.dirty(level(second)) &&
               session.project()->read_level(moved).level.document.record_at(0).name != "Unsaved second Level" &&
               session.find_level(fork)->document->record_at(0).name == "Unsaved second Level",
           "Save As publishes a new identity and the working content while preserving the original draft and saved file.");
    session.save_all();
    expect(!session.dirty() && session.project()->read_level(moved).level.document.record_at(0).name == "Unsaved second Level" &&
               std::abs(saved_roughness(fixture, fixture.second_material) - .37F) < .0001F,
           "Save All publishes all remaining drafts in the project.");
}

void startup_level_selection(fs::path const& root) {
    Fixture                 fixture(root);
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.project));
    auto const first_path = session.project()->startup_level();
    auto const first = session.open_level(first_path);
    auto const second_path = session.project()->levels_directory() / L"Second.tlevel";
    auto const second = session.add_level(create_default_level(), "Second", second_path);
    rejects([&] { session.set_startup_level(second); }, "An unsaved Level cannot become the startup Level.");
    expect(session.project()->startup_level() == first_path && !fs::exists(second_path),
           "Rejecting an unsaved Level leaves the original selection and draft intact.");
    session.save(level(second));

    auto const first_contents = session.project()->read_level(first_path).contents;
    auto const second_contents = session.project()->read_level(second_path).contents;
    auto const original_settings = session.project()->descriptor().render_settings;
    rename_camera(session, first, "A pending camera edit");
    auto const    pending_actions = session.unsaved_actions();
    NativeProject stale(fixture.project);

    session.set_startup_level(second);
    session.set_startup_level(second);
    rejects([&] { stale.set_startup_level(second); }, "A stale descriptor cannot publish a startup Level selection.");
    rejects([&] { stale.set_startup_level(first); }, "Even a same-ID selection must reject a stale descriptor.");
    expect(session.project()->startup_level() == second_path && session.unsaved_actions() == pending_actions &&
               session.dirty(level(first)) && session.can_undo(),
           "Startup selection updates independently of open drafts and undo history.");
    session.restore(HistoryDirection::Undo);
    expect(!session.dirty(level(first)) && session.project()->startup_level() == second_path,
           "Undo still reverts the previous Level edit rather than the persisted startup choice.");

    ProjectAuthoringSession reopened;
    reopened.reset(std::make_unique<NativeProject>(fixture.project));
    auto const& project = *reopened.project();
    expect(reopened.open_level(project.startup_level()) == second && project.descriptor().render_settings == original_settings,
           "Reopening uses the chosen Level without changing other project settings.");
    expect(project.read_level(first_path).contents == first_contents && project.read_level(second_path).contents == second_contents,
           "Changing the startup Level must not change either Level file, identity, or references.");
    reopened.set_startup_level({});
    NativeProject overview(fixture.project);
    expect(!overview.descriptor().startup_level && !overview.find_startup_level() && overview.levels().size() == 2,
           "Overview mode retains both saved documents without designating a startup Scene.");
    rejects([&] { static_cast<void>(overview.startup_level()); },
            "Headless consumers must choose a Scene explicitly when no startup is set.");
    overview.set_startup_level(first);
    expect(overview.startup_level() == first_path, "A saved Level can become the startup again.");
}

void shared_save_history(fs::path const& root) {
    Fixture                 fixture(root);
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.project));
    auto const first = session.open_level(session.project()->startup_level());
    auto const path = session.project()->levels_directory() / L"New.tlevel";
    auto const second = session.add_level(create_default_level(), "New", path);
    expect(session.unsaved_actions() == 1, "Creating a Level is a single dirty action.");
    session.restore(HistoryDirection::Undo);
    expect(!session.find_level(second)->document && session.unsaved_actions() == 0, "Undo removes an unsaved Level draft.");
    session.restore(HistoryDirection::Redo);
    session.save_all();
    expect(fs::exists(path) && session.unsaved_actions() == 0, "Saving all publishes the restored Level.");
    session.restore(HistoryDirection::Undo);
    expect(session.unsaved_actions() == 1 && session.dirty(level(second)), "Undo across a save marks the Level removal dirty.");
    session.save_all();
    expect(!fs::exists(path) && !session.dirty(), "Saving an undone Level creation removes its file.");
    session.restore(HistoryDirection::Redo);
    session.save_all();
    expect(session.project()->read_level(path).level.id == second, "Redo after deletion restores the Level with its original identity.");

    rename_camera(session, first, "Older level edit");
    auto draft = *session.find_level(first)->document;
    set_entity_name(draft, draft.active_camera, "Most recent level edit");
    auto       catalog = std::make_shared<assets::AssetDatabase>(*session.database());
    auto const imported = catalog->create("Imported material", assets::MaterialAsset{});
    auto       settings = session.settings();
    edit_render_setting(settings.values, "exposure_ev", "2");
    session.commit({.settings = std::move(settings)});
    session.commit({.level = first, .document = std::move(draft), .database = std::move(catalog)});
    expect(session.unsaved_actions() == 3, "A transaction spanning a Level and an asset counts once.");
    std::array const selected{asset(imported)};
    session.save(selected);
    expect(session.unsaved_actions() == 3 && session.dirty(level(first)),
           "A partial save leaves the Level's part of the same action pending.");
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
    auto const              id = session.add_level({}, "Opening scene", {}, {}, true);
    auto                    catalog = std::make_shared<assets::AssetDatabase>(*session.database());
    EntityWorld             source;
    create_entity(source, *catalog, EntityTemplate::Group, {});
    auto const imported = catalog->create("Imported object", assets::CompositionAsset{.graph = scene::SceneDocument{std::move(source)}});
    session.commit({.database = std::move(catalog)});
    auto       draft = *session.find_level(id)->document;
    auto const placed = place_composition_instance(draft, *session.database(), imported);
    session.commit({.level = id, .document = std::move(draft)});
    rejects([&] { session.publish_new_project(occupied.project, "Occupied", id); }, "The first save cannot replace an existing project.");
    expect(!session.project() && session.unsaved_actions() == 2, "A failed first save retains the standalone draft and history.");

    auto const destination = root / L"First save" / L"Documents.tproject";
    expect(session.publish_new_project(destination, "First save", id) == id && !session.dirty(),
           "First save preserves the Level identity and establishes a clean baseline.");
    expect(session.find_level(id)->name == "Opening scene" &&
               session.project()->read_level(session.project()->startup_level()).level.name == "Opening scene",
           "First save preserves an authored Level name.");
    session.restore(HistoryDirection::Undo);
    expect(session.find_level(id)->document->entities().empty() && session.database()->find(imported) && !session.dirty(asset(imported)) &&
               session.unsaved_actions() == 1,
           "Undo removes only the placement after first save.");
    session.restore(HistoryDirection::Redo);
    expect(session.find_level(id)->document->get<CompositionInstance>(placed).source == imported && !session.dirty(),
           "Redo restores the placement's original identity and returns to the saved baseline.");
    session.restore(HistoryDirection::Undo);
    session.restore(HistoryDirection::Undo);
    session.save_all();
    expect(session.project()->asset_store().find(imported) == nullptr, "The saved asset revision supports a later authored deletion.");
    session.restore(HistoryDirection::Redo);
    session.restore(HistoryDirection::Redo);
    session.save_all();
    expect(session.project()->read_level(session.project()->startup_level()).level.document.get<CompositionInstance>(placed).source ==
               imported,
           "Saving the restored asset and placement preserves their identities.");
}

void dependency_and_discard(fs::path const& root) {
    Fixture                 fixture(root);
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.project));
    auto const first = session.open_level(session.project()->startup_level());
    auto const new_path = session.project()->levels_directory() / L"Dependent.tlevel";
    auto const second = session.add_level(create_default_level(), "Dependent", new_path);
    auto       draft = *session.find_level(second)->document;
    auto       sibling = *session.find_level(first)->document;
    auto       catalog = std::make_shared<assets::AssetDatabase>(*session.database());
    catalog->set_material_parameter(fixture.first_material, "roughness", "0.73");
    auto const material = catalog->create("New assigned material", assets::MaterialAsset{}, L"Materials");
    auto const mesh_entity = create_entity(draft, *catalog, EntityTemplate::Box, {});
    auto const mesh = catalog->duplicate(draft.get<StaticMeshComponent>(mesh_entity).mesh, "Project box");
    draft.patch<StaticMeshComponent>(mesh_entity, [&](auto& component) { component.mesh = mesh; });
    auto const slot = catalog->find(mesh)->get<assets::StaticMeshAsset>()->slots.front().identifier();
    set_material_slot(draft, mesh_entity, slot, material);
    set_entity_name(sibling, sibling.active_camera, "Sibling edit in one transaction");
    session.commit({.level = second,
                    .document = std::move(draft),
                    .database = std::move(catalog),
                    .additional_levels = {{first, std::move(sibling)}}});
    auto const undone = session.restore(HistoryDirection::Undo);
    expect(std::ranges::contains(undone.documents, level(first)) && std::ranges::contains(undone.documents, level(second)) &&
               std::ranges::contains(undone.documents, asset(mesh)) && !session.dirty(level(first)) && !session.database()->find(mesh),
           "Both Levels and the new Mesh undo together.");
    session.restore(HistoryDirection::Redo);
    rejects([&] { session.discard(asset(material)); }, "Discard must keep the Material used by an authored Level draft.");
    expect(session.database()->find(material) && session.dirty(asset(material)) && session.dirty(level(second)) && session.can_undo(),
           "A rejected discard preserves its draft, dependents, and history.");

    auto const writes = session.save(level(second));
    expect(writes.documents.size() == 3 && std::ranges::contains(writes.documents, asset(material)) &&
               std::ranges::contains(writes.documents, asset(mesh)) && session.dirty(level(first)) &&
               session.dirty(asset(fixture.first_material)),
           "Save Level publishes new Mesh and Material dependencies, leaving compatible saved dependencies and sibling drafts alone.");
    NativeProject reopened(fixture.project);
    expect(reopened.asset_store().find(material) && reopened.asset_store().find(mesh) && reopened.read_level(new_path).level.id == second &&
               reopened.read_level(reopened.startup_level()).level.document.record_at(0).name != "Sibling edit in one transaction",
           "The Level and its required asset writes are visible as one batch on disk.");

    session.discard(level(first));
    expect(!session.dirty(level(first)), "Discard restores the selected Level's saved baseline.");
    expect(session.restore(HistoryDirection::Undo).documents == std::vector{level(first)} && session.dirty(level(first)),
           "Undo of Discard restores the dirty Level as its explicit target.");
    auto const untitled = session.add_level(create_default_level(), "Untitled", session.project()->levels_directory() / L"Untitled.tlevel");
    session.discard(level(untitled));
    expect(!session.find_level(untitled)->document && !session.dirty(level(untitled)), "Discard drops the live unsaved Level draft.");
    session.restore(HistoryDirection::Undo);
    expect(session.find_level(untitled)->document && session.dirty(level(untitled)), "Undo restores the unsaved draft under the same ID.");

    ProjectAuthoringSession fresh;
    fresh.reset(std::make_unique<NativeProject>(fixture.project));
    auto changed_slots = std::make_shared<assets::AssetDatabase>(*fresh.database());
    auto mesh_record = *changed_slots->find(mesh)->get<assets::StaticMeshAsset>();
    mesh_record.slots.front().id = "replacement_slot";
    changed_slots->replace(mesh, std::move(mesh_record));
    rejects([&] { fresh.commit({.database = std::move(changed_slots)}); },
            "An unopened saved Level's material overrides protect the Mesh slot it uses.");
    auto removed_material = std::make_shared<assets::AssetDatabase>(*fresh.database());
    removed_material->erase(material);
    rejects([&] { fresh.commit({.database = removed_material}); }, "An unopened saved Level prevents deleting its assigned Material.");
    expect(!fresh.dirty() && !fresh.can_undo(), "Rejected dependency edits leave a clean authoring session and no history entry.");

    expect(fresh.open_level(new_path) == second, "Open Level keeps the persisted ID.");
    auto updated = *fresh.find_level(second)->document;
    set_material_slot(updated, mesh_entity, slot, {});
    fresh.commit({.level = second, .document = std::move(updated), .database = std::move(removed_material)});
    rejects([&] { fresh.save(asset(material)); }, "The saved Level still needs its Material until the reference change is saved too.");
    expect(fresh.dirty(asset(material)) && fresh.dirty(level(second)), "A rejected partial save preserves both related drafts.");
    fresh.save_all();
    NativeProject published(fixture.project);
    expect(!published.asset_store().find(material) && !fresh.dirty(), "Save All can publish the Level edit and Material removal together.");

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
    auto const first = local.open_level(local.project()->startup_level());
    auto const source = local.project()->levels_directory() / L"Sibling.tlevel";
    auto const deleted = local.add_level(create_default_level(), "Sibling", source);
    rename_camera(local, deleted, "Saved sibling camera");
    local.save(level(deleted));
    expect(local.can_undo(), "The fixture has history before refresh.");
    expect(local.refresh().documents.empty() && local.can_undo(), "An unchanged refresh retains history.");

    ProjectAuthoringSession external;
    external.reset(std::make_unique<NativeProject>(fixture.project));
    external.open_level(external.project()->startup_level());
    external.open_level(source);
    rename_camera(external, first, "Camera changed externally");
    roughness(external, fixture.first_material, "0.41");
    auto settings = external.settings();
    edit_render_setting(settings.values, "exposure_ev", "2");
    external.commit({.settings = settings});
    external.save_all();
    auto const moved = external.project()->levels_directory() / L"Renamed.tlevel";
    external.relocate_level(first, moved, "Renamed");
    external.delete_level(deleted, {});

    rename_camera(local, first, "Local unsaved camera");
    rejects([&] { local.refresh(); }, "An external refresh must never replace unsaved drafts.");
    expect(local.dirty(level(first)) && local.can_undo() &&
               local.find_level(first)->document->record_at(0).name == "Local unsaved camera" && local.find_level(deleted)->document &&
               local.settings() != settings,
           "A rejected refresh preserves local state and history.");
    local.discard(level(first));
    auto const changed = local.refresh();
    expect(changed.documents.size() == 4U && std::ranges::contains(changed.documents, level(first)) &&
               std::ranges::contains(changed.documents, level(deleted)) &&
               std::ranges::contains(changed.documents, asset(fixture.first_material)) &&
               std::ranges::contains(changed.documents, *local.settings_document()),
           "Refresh identifies the externally edited asset and settings and the moved and deleted Levels.");
    expect(!local.dirty() && !local.can_undo() && !local.can_redo() && !local.find_level(deleted) &&
               local.find_level(first)->path == moved && local.settings() == settings &&
               local.find_level(first)->document->record_at(0).name == "Camera changed externally" &&
               std::abs(local.database()->find(fixture.first_material)->get<assets::MaterialAsset>()->surface.roughness - .41F) < .0001F,
           "Refresh accepts the external snapshot by document identity and invalidates history based on the old disk state.");

    fs::remove(moved);
    auto const removed_startup = local.refresh();
    expect(removed_startup.documents == std::vector{level(first)} && !local.find_level(first) && !local.project()->find_startup_level() &&
               local.project()->descriptor().startup_level == first,
           "Refresh reports a deleted startup Level and keeps the configured startup identity.");
}

void concurrent_save(fs::path const& root) {
    Fixture                 fixture(root);
    ProjectAuthoringSession current, other;
    current.reset(std::make_unique<NativeProject>(fixture.project));
    other.reset(std::make_unique<NativeProject>(fixture.project));
    auto const id = current.open_level(current.project()->startup_level());
    auto const before = current.find_level(id)->saved->contents;
    rename_camera(current, id, "Draft waiting for save");
    roughness(current, fixture.first_material, "0.61");
    roughness(other, fixture.first_material, "0.47");
    other.save(asset(fixture.first_material));
    rejects([&] { current.save_all(); }, "Save All must reject a stale saved revision.");
    NativeProject reopened(fixture.project);
    expect(current.dirty(level(id)) && current.dirty(asset(fixture.first_material)) && current.can_undo() &&
               reopened.read_level(reopened.startup_level()).contents == before &&
               std::abs(saved_roughness(fixture, fixture.first_material) - .47F) < .0001F,
           "A conflicting asset save leaves Level disk state, both drafts, and history unchanged.");
}

void authoring_validation_is_independent_of_render_payloads() {
    ProjectAuthoringSession session;
    assets::AssetDatabase   catalog;
    auto                    draft = create_default_level();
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
    auto const id = session.add_level(std::move(draft), "Headless Level");
    auto       renamed = *session.find_level(id)->document;
    set_entity_name(renamed, renamed.active_camera, "Renamed Camera");
    auto const metadata = session.commit({.level = id, .document = std::move(renamed)});
    expect(metadata.documents == std::vector{level(id)} && metadata.render_inputs.empty() && payload_loads == 0,
           "Level metadata edits publish without loading unavailable preview bulk or rebuilding the viewport.");
    expect(session.restore(HistoryDirection::Undo).render_inputs.empty() && session.restore(HistoryDirection::Redo).render_inputs.empty(),
           "Undo and Redo preserve the same metadata-only change semantics.");

    auto edited_assets = std::make_shared<assets::AssetDatabase>(*session.database());
    edited_assets->rename(material, "Renamed Material");
    expect(session.commit({.database = edited_assets}).render_inputs.empty(), "Renaming an asset preserves render inputs.");
    edited_assets = std::make_shared<assets::AssetDatabase>(*session.database());
    edited_assets->set_material_parameter(material, "roughness", "0.71");
    expect(session.commit({.database = edited_assets}).render_inputs == std::vector{asset(material)} && payload_loads == 0,
           "A material parameter edit identifies the affected asset without loading texture pixels.");

    auto moved = *session.find_level(id)->document;
    set_world_position(moved, mesh_entity, {1, 2, 3});
    expect(session.commit({.level = id, .document = std::move(moved)}).render_inputs == std::vector{level(id)},
           "A transform edit identifies the affected render inputs.");

    auto invalid = *session.find_level(id)->document;
    invalid.patch<Environment>(invalid.active_environment, [&](auto& component) { component.texture = material; });
    rejects([&] { session.commit({.level = id, .document = std::move(invalid)}); },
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
    auto const id = setup.open_level(setup.project()->startup_level());
    auto       document = *setup.find_level(id)->document;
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
    setup.commit({.level = id, .document = std::move(document), .database = std::move(catalog)});
    setup.save_all();

    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.project));
    auto edited = std::make_shared<assets::AssetDatabase>(*session.database());
    edited->set_material_texture(fixture.second_material, "base_color_texture", assets::AssetTextureBinding{texture, 1});
    rejects([&] { session.commit({.database = edited}); }, "An unopened Level protects the UV channel of its assigned Material.");
    expect(!session.dirty() && !session.can_undo(), "Rejection preserves the clean session and its history.");

    session.open_level(session.project()->startup_level());
    auto repaired = *session.find_level(id)->document;
    set_material_slot(repaired, mesh_entity, slot, {});
    session.commit({.level = id, .document = std::move(repaired), .database = std::move(edited)});
    auto const key = asset(fixture.second_material);
    rejects([&] { session.save(key); }, "A partial save cannot invalidate the older saved version of a repaired Level.");
    expect(session.dirty(key) && session.dirty(level(id)), "A rejected partial save leaves both edited drafts available.");
    session.save_all();
    ProjectAuthoringSession reopened;
    reopened.reset(std::make_unique<NativeProject>(fixture.project));
    expect(!session.dirty() && reopened.open_level(reopened.project()->startup_level()) == id &&
               reopened.database()->resolve_authored_material(fixture.second_material).textures.front().texcoord == 1,
           "Save All atomically publishes the compatible combination of Level and Material.");

    auto&      project = *reopened.project();
    auto const before = project.read_level(project.startup_level());
    auto       invalid_level = before.level;
    ++invalid_level.revision;
    set_material_slot(invalid_level.document, mesh_entity, slot, fixture.second_material);
    auto const write = project.level_write(before.path, invalid_level, &before);
    rejects([&] { project.write({}, std::span(&write, 1)); },
            "NativeProject must reject a staged Level with an incompatible material binding.");
    expect(project.read_level(before.path).contents == before.contents,
           "Rejecting a staged Level preserves the original document and its revision.");

    auto reusable = std::make_shared<assets::AssetDatabase>(*reopened.database());
    set_material_slot(invalid_level.document, mesh_entity, slot, fixture.first_material);
    auto const composition = reusable->create("Unused Composition", capture_composition(invalid_level.document, mesh_entity));
    reopened.commit({.database = reusable});
    reopened.save(asset(composition));
    reusable = std::make_shared<assets::AssetDatabase>(*reopened.database());
    reusable->set_material_texture(fixture.first_material, "base_color_texture", assets::AssetTextureBinding{texture, 1});
    rejects([&] { reopened.commit({.database = reusable}); }, "An unused Composition protects the UV channel of its assigned Material.");
    auto const original = project.asset_store().find(fixture.first_material)->metadata.revision;
    auto const asset_write = assets::NativeAssetWrite{*reusable->find(fixture.first_material), original, {}};
    rejects([&] { project.write(std::span(&asset_write, 1)); },
            "NativeProject must validate saved Composition dependencies before publishing a Material.");
    expect(project.asset_store().find(fixture.first_material)->metadata.revision == original && !reopened.dirty(),
           "Rejecting a Composition dependency change preserves the saved asset, its revision, and the session.");
}
} // namespace

TEST(SceneProjectAuthoringSession, ProjectSettingsLifecycle) {
    tajs::test::TestDirectory temp;
    project_settings_lifecycle(temp.path());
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
    startup_level_selection(temp.path());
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
    auto const containing = session.open_level(session.project()->startup_level());
    auto const source = session.add_level(create_default_level(), "Source", {}, {}, true);
    auto const original = session.find_level(source)->document->record_at(0).name;

    rename_camera(session, source, "Source edit");
    rename_camera(session, containing, "Containing edit");
    ASSERT_TRUE(session.can_restore(HistoryDirection::Undo, level(source)));
    EXPECT_EQ(session.restore(HistoryDirection::Undo, level(source)).documents, std::vector{level(source)});
    EXPECT_EQ(session.find_level(source)->document->record_at(0).name, original);
    EXPECT_EQ(session.find_level(containing)->document->record_at(0).name, "Containing edit");
    EXPECT_FALSE(session.can_restore(HistoryDirection::Undo, level(source)));
    EXPECT_EQ(session.restore(HistoryDirection::Redo, level(source)).documents, std::vector{level(source)});
    EXPECT_EQ(session.find_level(source)->document->record_at(0).name, "Source edit");

    auto first = *session.find_level(source)->document;
    auto second = *session.find_level(containing)->document;
    set_entity_name(first, first.active_camera, "Grouped source edit");
    set_entity_name(second, second.active_camera, "Grouped containing edit");
    session.commit({.level = source, .document = std::move(first), .additional_levels = {{containing, std::move(second)}}});
    EXPECT_FALSE(session.can_restore(HistoryDirection::Undo, level(source)));
    EXPECT_TRUE(session.restore(HistoryDirection::Undo, level(source)).documents.empty());
    EXPECT_EQ(session.restore(HistoryDirection::Undo).documents.size(), 2U);
    EXPECT_EQ(session.find_level(source)->document->record_at(0).name, "Source edit");
    EXPECT_EQ(session.find_level(containing)->document->record_at(0).name, "Containing edit");

    auto owned_scene = *session.find_level(source)->document;
    set_entity_name(owned_scene, owned_scene.active_camera, "Grouped source and asset");
    auto catalog = std::make_shared<assets::AssetDatabase>(*session.database());
    ASSERT_TRUE(catalog->set_material_parameter(fixture.first_material, "roughness", "0.29"));
    session.commit({.level = source, .document = std::move(owned_scene), .database = std::move(catalog), .history_owner = level(source)});
    roughness(session, fixture.first_material, "0.74");
    EXPECT_FALSE(session.can_restore(HistoryDirection::Undo, level(source)));
    session.restore(HistoryDirection::Undo);
    ASSERT_TRUE(session.can_restore(HistoryDirection::Undo, level(source)));
    EXPECT_EQ(session.restore(HistoryDirection::Undo, level(source)).documents.size(), 2U);
    EXPECT_EQ(session.find_level(source)->document->record_at(0).name, "Source edit");
}

TEST(SceneProjectAuthoringSession, UpgradeLegacyScenes) {
    test::TestDirectory   scratch;
    auto const            descriptor = scratch.path() / L"Campus.tproject";
    assets::AssetDatabase database;
    SceneDocument         lamp;
    auto const            bulb = allocate_entity_id(lamp);
    lamp.insert({.name = "Bulb", .position = {0, 2, 0}, .id = bulb});
    lamp.set<LightComponent>(bulb, {.kind = LightKind::Point, .properties = {.intensity = 120}});
    auto const source = database.create("Streetlamp", assets::CompositionAsset{std::move(lamp)});
    auto       campus = create_default_level();
    auto const first = place_composition_instance(campus, database, source, {5, 0, 0});
    auto const second = place_composition_instance(campus, database, source, {-5, 0, 0});
    auto const resolved = resolve_compositions(campus, database);
    auto       edited = resolved.graph;
    edited.patch<LightComponent>(first, [](auto& value) { value.properties.intensity = 75; });
    ASSERT_TRUE(store_composition_edits(campus, resolved, edited));
    auto const campus_id = assets::new_asset_id();
    create_native_project(descriptor, "Campus", {.id = campus_id, .name = "Campus", .document = campus}, database);

    NativeProject legacy(descriptor);
    auto const    old_path = legacy.startup_level();
    auto const    old_source = legacy.asset_store().find(source)->path;
    auto const    old_contents = legacy.read_level(old_path).contents;
    auto const    preview = legacy.upgrade_scenes(false);
    ASSERT_EQ(preview.size(), 2U);
    EXPECT_EQ(legacy.read_level(old_path).contents, old_contents);
    EXPECT_TRUE(fs::exists(old_source));
    auto const destination = fs::path(old_source).replace_extension(L".tscene");
    {
        std::ofstream collision(destination);
        collision << "occupied";
    }
    EXPECT_THROW(legacy.upgrade_scenes(true), std::exception);
    EXPECT_EQ(legacy.read_level(old_path).contents, old_contents);
    EXPECT_TRUE(fs::exists(old_source));
    fs::remove(destination);
    ASSERT_EQ(legacy.upgrade_scenes(true).size(), 2U);
    EXPECT_FALSE(fs::exists(old_path));
    EXPECT_FALSE(fs::exists(old_source));
    EXPECT_TRUE(legacy.upgrade_scenes(true).empty());
    EXPECT_TRUE(legacy.descriptor().scene_format);
    EXPECT_EQ(legacy.descriptor().startup_level, campus_id);
    ASSERT_TRUE(is_native_scene(legacy.startup_level()));
    ASSERT_TRUE(legacy.asset_store().find(source)->metadata.scene_document);

    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(descriptor));
    ASSERT_EQ(session.open_level(session.project()->startup_level()), campus_id);
    ASSERT_EQ(session.open_level(destination), source);
    auto after = resolve_compositions(*session.find_level(campus_id)->document, *session.database()).graph;
    EXPECT_FLOAT_EQ(after.get<LightComponent>(first).properties.intensity, 75);
    EXPECT_FLOAT_EQ(after.get<LightComponent>(second).properties.intensity, 120);
    EXPECT_FLOAT_EQ(after.record(first).position.x, 5);
    EXPECT_FLOAT_EQ(after.record(second).position.x, -5);
    auto const saved_host = session.project()->read_level(session.project()->startup_level()).contents;
    auto       source_draft = *session.find_level(source)->document;
    source_draft.patch<LightComponent>(bulb, [](auto& value) { value.properties.intensity = 160; });
    session.commit({.level = source, .document = std::move(source_draft)});
    ASSERT_TRUE(session.dirty(level(source)));
    EXPECT_FALSE(session.dirty(level(campus_id)));
    session.save(level(source));
    EXPECT_EQ(session.project()->read_level(session.project()->startup_level()).contents, saved_host);
    after = resolve_compositions(*session.find_level(campus_id)->document, *session.database()).graph;
    EXPECT_FLOAT_EQ(after.get<LightComponent>(first).properties.intensity, 75);
    EXPECT_FLOAT_EQ(after.get<LightComponent>(second).properties.intensity, 160);
    session.set_startup_level(source);
    EXPECT_EQ(NativeProject(descriptor).startup_level(), destination);
    session.set_startup_level(campus_id);
    EXPECT_EQ(NativeProject(descriptor).descriptor().startup_level, campus_id);
}

TEST(SceneProjectAuthoringSession, CreateAndLinkScenes) {
    test::TestDirectory scratch;
    auto const          descriptor = scratch.path() / L"Campus.tproject";
    create_native_scene_project(descriptor, "Campus");
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(descriptor));
    auto const campus = session.open_level(session.project()->startup_level());
    ASSERT_TRUE(session.is_scene(campus));
    SceneDocument lamp;
    auto const    bulb = allocate_entity_id(lamp);
    lamp.insert({.name = "Bulb", .position = {0, 2, 0}, .id = bulb});
    lamp.set<LightComponent>(bulb, {.kind = LightKind::Point, .properties = {.intensity = 120}});
    auto const source = session.add_level(std::move(lamp), "Streetlamp", scratch.path() / L"Content/Scenes/Streetlamp.tscene");
    auto       campus_draft = *session.find_level(campus)->document;
    auto const first = place_composition_instance(campus_draft, *session.database(), source, {5, 0, 0});
    auto const second = place_composition_instance(campus_draft, *session.database(), source, {-5, 0, 0});
    session.commit({.level = campus, .document = campus_draft});
    session.save(level(campus));
    EXPECT_FALSE(session.dirty(level(source)));
    auto const host_path = session.project()->startup_level();
    auto const host_bytes = session.project()->read_level(host_path).contents;
    auto const projection = resolve_compositions(campus_draft, *session.database());
    auto const first_member = std::ranges::find(projection.origins, first, &CompositionEntityOrigin::instance)->entity;
    auto const second_member = std::ranges::find(projection.origins, second, &CompositionEntityOrigin::instance)->entity;
    EXPECT_NE(first, first_member);
    EXPECT_NE(second, second_member);

    auto displayed = campus_draft;
    static_cast<EntityWorld&>(displayed) = projection.graph;
    auto preview = displayed;
    set_world_position(preview, first_member, {5, 3, 0});
    auto source_draft = *session.find_level(source)->document;
    ASSERT_TRUE(store_source_context_edits(source_draft, projection, displayed, preview, first, *session.database()));
    session.commit({.level = source, .document = std::move(source_draft)});
    EXPECT_FLOAT_EQ(session.find_level(source)->document->record(bulb).position.y, 3);
    EXPECT_FALSE(session.dirty(level(campus)));
    ASSERT_FALSE(session.restore(HistoryDirection::Undo, level(source)).documents.empty());
    EXPECT_FLOAT_EQ(session.find_level(source)->document->record(bulb).position.y, 2);
    ASSERT_FALSE(session.restore(HistoryDirection::Redo, level(source)).documents.empty());
    session.save(level(source));
    EXPECT_EQ(session.project()->read_level(host_path).contents, host_bytes);
    auto const             linked = resolve_compositions(*session.find_level(campus)->document, *session.database());
    EntityTransforms const transforms(linked.graph);
    EXPECT_FLOAT_EQ(transforms.position(*transforms.index(first_member)).x, 5);
    EXPECT_FLOAT_EQ(transforms.position(*transforms.index(second_member)).x, -5);
    EXPECT_FLOAT_EQ(transforms.position(*transforms.index(first_member)).y, 3);
    EXPECT_FLOAT_EQ(transforms.position(*transforms.index(second_member)).y, 3);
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

TEST(SceneProjectAuthoringSession, OutdoorAtmosphereUndoAndReopen) {
    test::TestDirectory     scratch;
    Fixture                 fixture(scratch.path());
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(fixture.project));
    auto const id = session.open_level(session.project()->startup_level());
    auto       document = *session.find_level(id)->document;
    auto       assets = *session.database();
    auto const environment = create_entity(document, assets, EntityTemplate::Environment, {});
    document.active_environment = environment;
    session.commit({.level = id, .document = document});

    auto const original = document.get<Environment>(environment);
    ASSERT_TRUE(apply_property_edit(document, {environment, "environment.aerial_strength", "2.5"}));
    ASSERT_TRUE(apply_property_edit(document, {environment, "environment.fog_density", "0.03"}));
    ASSERT_TRUE(apply_property_edit(document, {environment, "environment.fog_base_height", "-5 m"}));
    ASSERT_TRUE(apply_property_edit(document, {environment, "environment.fog_height_falloff", "8 m"}));
    ASSERT_TRUE(apply_property_edit(document, {environment, "environment.fog_range", "1.5 km"}));
    auto const authored = document.get<Environment>(environment);
    EXPECT_THROW(apply_property_edit(document, {environment, "environment.fog_height_falloff", "0 m"}), std::runtime_error);
    EXPECT_EQ(document.get<Environment>(environment), authored);
    session.commit({.level = id, .document = std::move(document)});
    session.restore(HistoryDirection::Undo);
    EXPECT_EQ(session.find_level(id)->document->get<Environment>(environment), original);
    session.restore(HistoryDirection::Redo);
    EXPECT_EQ(session.find_level(id)->document->get<Environment>(environment), authored);
    session.save(level(id));

    NativeProject reopened(fixture.project);
    auto const    saved = reopened.read_level(reopened.startup_level());
    EXPECT_EQ(saved.level.document.get<Environment>(environment), authored);
}
