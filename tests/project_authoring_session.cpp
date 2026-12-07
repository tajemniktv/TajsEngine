#include "engine/scene/authoring.h"
#include "engine/project/project_authoring_session.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>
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
        first_material = catalog.create("Default Surface", assets::MaterialAsset{}, L"Materials");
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
               session.find_level(first)->document->objects.front().name == "Unsaved first Level",
           "Material Undo affects only the Material even when unrelated Level drafts are loaded.");
    session.restore(HistoryDirection::Redo);
    auto const save_level = session.save(level(second));
    expect(save_level.documents == std::vector{level(second)} && session.project()->read_level(path).level.id == second &&
               session.dirty(level(first)) && session.dirty(asset(fixture.second_material)),
           "First Level save preserves its draft identity and leaves unrelated edits dirty.");

    rename_camera(session, second, "Unsaved second Level");
    auto const moved = session.project()->levels_directory() / L"Renamed.tlevel";
    expect(session.relocate_level(second, moved, "Renamed") == second && !fs::exists(path) && session.open_level(moved) == second &&
               session.dirty(level(second)) && session.find_level(second)->document->objects.front().name == "Unsaved second Level",
           "Rename keeps the registered identity and its dirty draft.");
    auto const fork_path = session.project()->levels_directory() / L"Fork.tlevel";
    auto const fork = session.save_level_as(second, fork_path);
    expect(fork != second && session.project()->read_level(fork_path).level.id == fork && session.dirty(level(second)) &&
               session.project()->read_level(moved).level.document.objects.front().name != "Unsaved second Level" &&
               session.find_level(fork)->document->objects.front().name == "Unsaved second Level",
           "Save As publishes a new identity and the working content while preserving the original draft and saved file.");
    session.save_all();
    expect(!session.dirty() && session.project()->read_level(moved).level.document.objects.front().name == "Unsaved second Level" &&
               std::abs(saved_roughness(fixture, fixture.second_material) - .37F) < .0001F,
           "Save All publishes all remaining drafts in the project.");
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
    auto const mesh = draft.objects.back().components.static_mesh->mesh;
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
               reopened.read_level(reopened.startup_level()).level.document.objects.front().name != "Sibling edit in one transaction",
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
} // namespace

int main(int argc, char** argv) try {
    if (argc != 2) {
        throw std::invalid_argument("Expected a fixture directory.");
    }
    specific_saves_and_identity(argv[1]);
    dependency_and_discard(argv[1]);
    concurrent_save(argv[1]);
    return 0;
} catch (std::exception const& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
