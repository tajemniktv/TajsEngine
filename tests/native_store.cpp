#include "engine/assets/native_asset_store.h"
#include "engine/scene/components.h"
#include "engine/scene/evaluated_world.h"
#include "engine/scene/native_project.h"
#include "engine/scene/project_authoring.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {

namespace fs = std::filesystem;
namespace assets = tajs::assets;
namespace scene = tajs::scene;

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

template <class Operation> void expect_failure(Operation operation, std::string_view error_text) {
    try {
        operation();
    } catch (const std::exception& error) {
        if (std::string_view(error.what()).find(error_text) == std::string_view::npos)
            throw;
        return;
    }
    throw std::runtime_error("An invalid project operation succeeded.");
}

void write_text(const fs::path& path, std::string_view text) {
    std::ofstream out(path, std::ios::binary);
    if (!(out << text) || !out.flush())
        throw std::runtime_error("Could not write recovery fixture.");
}

std::shared_ptr<const assets::MeshAsset> triangle() {
    assets::MeshAsset mesh;
    mesh.min = {-1, 0, 0};
    mesh.max = {1, 1, 0};
    mesh.vertices = {{{-1, 0, 0}}, {{1, 0, 0}}, {{0, 1, 0}}};
    mesh.indices = {0, 1, 2};
    return std::make_shared<const assets::MeshAsset>(std::move(mesh));
}

void check_project_slots(const fs::path& base) {
    const auto root = fs::absolute(base / fs::path(assets::asset_id_string(assets::new_asset_id())));
    const auto descriptor = root / L"Slots.tproject";
    scene::create_native_project(descriptor, "Slots");
    scene::NativeProject  project(descriptor);
    const auto            closed_path = project.levels_directory() / L"Closed.tlevel";
    assets::AssetDatabase empty, authored;
    const auto            material = authored.create("Finish", assets::MaterialAsset{});
    const auto            mesh = authored.create("Frame", assets::StaticMeshAsset{{{triangle(), 0}}, {{"Panel", material, "panel", {}}}});
    scene::LevelDocument  level;
    const auto            entity_id = scene::place_mesh(level, mesh, "Closed placement");
    scene::set_material_slot(level, entity_id, "panel", material);
    level.objects.front().components.static_mesh->visible = false;
    const auto composition = authored.create("Assembly", scene::capture_composition(level, entity_id));
    auto       revisions = scene::project_asset_revisions(project);
    const auto saved = scene::save_project_level(project, closed_path, level, nullptr, empty, authored, revisions);
    auto       baseline = project.asset_store().load_catalog();

    fs::rename(root / L"Bulk", root / L"offline-bulk");
    const auto references = scene::find_project_references(&project, mesh);
    require(
        references.size() == 2 &&
            std::ranges::any_of(references,
                                [&](const auto& ref) {
                                    return ref.kind == scene::ProjectReferenceKind::Level && ref.owner == saved.level.id &&
                                           ref.path == saved.path && !ref.entity;
                                }) &&
            std::ranges::any_of(
                references, [&](const auto& ref) { return ref.kind == scene::ProjectReferenceKind::Asset && ref.owner == composition; }),
        "Project reference queries must include closed Levels and compositions without loading bulk.");
    const scene::LevelDocument removed;
    const auto                 draft_refs = scene::find_project_references(&project, mesh, &baseline, &removed, saved.path);
    require(draft_refs.size() == 1 && draft_refs.front().owner == composition,
            "The active draft must replace its saved Level in project reference results.");
    const auto active_refs = scene::find_project_references(&project, mesh, &baseline, &level, saved.path);
    require(active_refs.size() == 2 && std::ranges::any_of(active_refs,
                                                           [&](const auto& ref) {
                                                               return ref.kind == scene::ProjectReferenceKind::Level &&
                                                                      ref.owner == saved.level.id && ref.entity == entity_id &&
                                                                      ref.name == "Closed placement";
                                                           }),
            "An open Level reference must identify its draft entity.");
    fs::rename(root / L"offline-bulk", root / L"Bulk");

    auto invalid_material = level;
    scene::set_material_slot(invalid_material, entity_id, "panel", mesh);
    expect_failure([&] { scene::save_project_level(project, closed_path, invalid_material, &saved, baseline, baseline, revisions); },
                   "needs a Material or Material Instance");

    auto revised = baseline;
    auto changed_mesh = *revised.find(mesh)->get<assets::StaticMeshAsset>();
    changed_mesh.slots.front().id = "insert";
    revised.replace(mesh, std::move(changed_mesh));
    expect_failure([&] { scene::write_project_changes(project, baseline, revised, revisions); }, "Assembly.tasset");

    auto repaired = level;
    scene::set_material_slot(repaired, entity_id, "panel", {});
    scene::set_material_slot(repaired, entity_id, "insert", material);
    revised.replace(composition, scene::capture_composition(repaired, entity_id));
    expect_failure([&] { scene::write_project_changes(project, baseline, revised, revisions); }, "Closed.tlevel");
    expect_failure([&] { scene::save_project_level(project, closed_path, level, &saved, baseline, revised, revisions); },
                   "Material slot 'panel'");
    require(revisions.at(mesh) == 1 && revisions.at(composition) == 1 &&
                project.asset_store().find(mesh)->metadata.mesh_slots == std::vector<std::string>{"panel"} &&
                project.asset_store().find(composition)->metadata.slot_references.front().slot == "panel" &&
                project.read_level(closed_path).contents == saved.contents,
            "A rejected slot transaction must leave the previous assets, Level and revisions intact.");

    const auto           updated = scene::save_project_level(project, closed_path, repaired, &saved, baseline, revised, revisions);
    scene::NativeProject reopened(descriptor);
    const auto           persisted = reopened.read_level(closed_path);
    require(updated.level.revision == saved.level.revision + 1 && persisted.contents == updated.contents &&
                reopened.asset_store().find(mesh)->metadata.mesh_slots == std::vector<std::string>{"insert"} &&
                reopened.asset_store().find(composition)->metadata.slot_references.front().slot == "insert" &&
                persisted.level.document.objects.front().components.static_mesh->materials.front().slot == "insert",
            "A single save must be able to replace a slot and repair its Level and composition assignments together.");
}

void run(const fs::path& base) {
    const auto root = fs::absolute(base / fs::path(assets::asset_id_string(assets::new_asset_id())));
    const auto descriptor = root / L"Recovery.tproject";
    scene::create_native_project(descriptor, "Recovery");
    scene::NativeProject  project(descriptor);
    auto&                 store = project.asset_store();
    assets::AssetDatabase draft;
    const auto            material = draft.create("Surface", assets::MaterialAsset{});
    const auto            mesh = draft.create("Triangle", assets::StaticMeshAsset{{{triangle(), 0}}, {{"Main", material, "surface", {}}}});
    const auto            level = project.read_level(project.startup_level());
    auto                  edited = level.level;
    ++edited.revision;
    scene::place_mesh(edited.document, mesh, "Placed triangle");
    const auto       level_write = project.level_write(level.path, edited, &level);
    const std::array assets_to_save{
        assets::NativeAssetWrite{*draft.find(material), std::nullopt, {}},
        assets::NativeAssetWrite{*draft.find(mesh), std::nullopt, {}},
    };
    store.write(assets_to_save, std::span(&level_write, 1));

    const auto copy = store.duplicate(mesh, 1, "Triangle copy");
    require(copy != mesh && store.load(copy).dependencies() == std::vector{material},
            "Duplicate did not get its own identity with the same material reference.");
    const auto old_path = store.find(mesh)->path;
    store.move(mesh, 1, L"Content/Moved");
    require(!fs::exists(old_path) && fs::exists(store.find(mesh)->path), "Move only changed index metadata.");
    expect_failure([&] { store.move(mesh, 1, L"Content/Invalid"); }, "revision");
    expect_failure([&] { store.erase(material, 1); }, "refer");
    expect_failure([&] { store.erase(mesh, 2, [&](auto id) { project.check_level_references(id); }); }, "level refers");

    const auto published = store.find(mesh)->path;
    const auto journal = root / L".tajs-native-transaction";
    fs::create_directory(journal);
    const auto        relative = published.lexically_relative(root).generic_string();
    const std::string signature = "tajs_native_transaction 1\n";
    const auto        replacement = "\"" + relative + "\" \"" + relative + "\"";
    const auto        removed = store.find(copy)->path;
    const auto        deletion = "\"" + removed.lexically_relative(root).generic_string() + "\" \"\"\n";
    const std::string addition = "\"\" \"Content/Partial.tasset\"\n";
    fs::rename(published, journal / L"old-0");
    fs::rename(removed, journal / L"old-1");
    write_text(published, "partially published replacement");
    write_text(root / L"Content/Partial.tasset", "partially published create");
    write_text(journal / L"old-9.123.456.tmp", "interrupted temporary file");

    const auto             reopen = [&] { scene::NativeProject incomplete(descriptor); };
    const std::string_view orphan = "backup has no journal operation";
    expect_failure(reopen, orphan);
    write_text(journal / L"journal", signature);
    expect_failure(reopen, "Incomplete native project transaction journal");
    write_text(journal / L"journal", signature + replacement);
    expect_failure(reopen, "Invalid native project transaction operation");
    write_text(journal / L"journal", signature + replacement + "\n");
    expect_failure(reopen, orphan);
    write_text(journal / L"journal", signature + replacement + "\n" + addition);
    expect_failure(reopen, orphan);
    require(fs::exists(journal / L"old-0") && fs::exists(journal / L"old-1") && fs::exists(journal / L"journal"),
            "An incomplete transaction journal must preserve the rollback backups.");

    write_text(journal / L"journal", signature + replacement + "\n" + deletion + addition);

    scene::NativeProject reopened(descriptor);
    require(!fs::exists(journal) && !fs::exists(root / L"Content/Partial.tasset") && fs::exists(removed) &&
                reopened.asset_store().load(mesh).revision == 2,
            "Reopening did not recover an interrupted multi-file save.");

    fs::create_directory(journal);
    write_text(journal / L"committed", "committed\n");
    write_text(journal / L"old-0", "obsolete backup");
    reopen();
    require(!fs::exists(journal), "Reopening did not finish cleaning up a committed transaction.");
    const auto opened = scene::open_level(descriptor);
    const auto placement = std::ranges::find(opened.document.objects, "Placed triangle", &scene::SceneObject::name);
    const auto evaluated = scene::evaluate_world(opened.document, opened.assets);
    require(placement != opened.document.objects.end() && evaluated.sections.size() == 1 &&
                evaluated.sections.front().mesh->indices == std::vector<std::uint32_t>{0, 1, 2},
            "The closed level lost the geometry of an independently moved asset.");

    auto& reopened_store = reopened.asset_store();
    auto  updated = reopened_store.load(mesh);
    auto  renamed_slots = *updated.get<assets::StaticMeshAsset>();
    renamed_slots.slots.front().name = "Renamed surface";
    updated.payload = std::make_shared<const assets::AssetPayload>(std::move(renamed_slots));
    ++updated.revision;
    auto authored = reopened.read_level(level.path);
    auto revised_level = authored.level;
    ++revised_level.revision;
    scene::set_material_slot(revised_level.document, placement->id, "surface", material);
    const auto revised_write = reopened.level_write(authored.path, revised_level, &authored);
    const auto revised_mesh = assets::NativeAssetWrite{updated, 2, {}};
    reopened_store.write(std::span(&revised_mesh, 1), std::span(&revised_write, 1));
    const auto final = scene::open_level(descriptor);
    const auto final_world = scene::evaluate_world(final.document, final.assets);
    const auto entity = std::ranges::find(final.document.objects, placement->id, &scene::SceneObject::id);
    require(entity != final.document.objects.end() && entity->components.static_mesh->materials.front().slot == "surface" &&
                final_world.sections.size() == 1,
            "Renaming a material slot label invalidated its placement assignment.");

    fs::rename(root / L"Bulk", root / L"offline-bulk");
    const auto  index_only = reopened_store.load_catalog();
    const auto* metadata = index_only.find(mesh);
    require(metadata && metadata->kind() == assets::AssetKind::StaticMesh && metadata->dependencies() == std::vector{material},
            "The native catalog opened unrelated authored bulk during metadata discovery.");
    expect_failure([&] { static_cast<void>(metadata->get<assets::StaticMeshAsset>()); }, "bulk");
    fs::rename(root / L"offline-bulk", root / L"Bulk");

    auto       revisions = scene::project_asset_revisions(reopened);
    const auto saved_assets = reopened_store.load_catalog();
    auto       removed_assets = saved_assets;
    removed_assets.erase(mesh);
    expect_failure([&] { scene::write_project_changes(reopened, saved_assets, removed_assets, revisions); }, "authored level refers");

    const auto saved_level = reopened.read_level(authored.path);
    auto       removed_level = saved_level.level;
    ++removed_level.revision;
    scene::remove_entity(removed_level.document, placement->id);
    const auto removed_write = reopened.level_write(saved_level.path, removed_level, &saved_level);
    scene::write_project_changes(reopened, saved_assets, removed_assets, revisions, std::span(&removed_write, 1));
    require(!reopened_store.find(mesh), "Removing the final level reference in the same save should allow deletion.");

    const auto committed_removal = reopened.read_level(saved_level.path);
    auto       restored_level = saved_level.level;
    restored_level.revision = committed_removal.level.revision + 1;
    const auto restored_write = reopened.level_write(saved_level.path, restored_level, &committed_removal);
    scene::write_project_changes(reopened, removed_assets, saved_assets, revisions, std::span(&restored_write, 1));
    const auto restored = scene::open_level(descriptor);
    require(reopened_store.load(mesh).revision == saved_assets.find(mesh)->revision + 1 &&
                scene::evaluate_world(restored.document, restored.assets).sections.size() == 1,
            "Restoring an authored revision should bring back its stable asset identity with a newer saved revision.");
}

void check_configurable_roots(const fs::path& base) {
    const auto root = base / (L"layout-" + fs::path(assets::asset_id_string(assets::new_asset_id())).wstring());
    const auto descriptor = root / "Layout.tproject";
    scene::create_native_project(descriptor, "Custom layout", {{L"Game", L"Library"}, L"Game/Worlds"});
    scene::NativeProject project(descriptor);
    require(project.startup_level() == root / L"Game/Worlds/Main.tlevel", "Startup Level must resolve through the authored roots.");
    auto&                          store = project.asset_store();
    assets::AssetDatabase          database;
    const auto                     material = database.create("Secondary material", assets::MaterialAsset{});
    const assets::NativeAssetWrite write{*database.find(material), std::nullopt, root / L"Library/Secondary.tasset"};
    store.write(std::span(&write, 1));
    scene::NativeProject reopened(descriptor);
    require(reopened.asset_store().find(material) && reopened.asset_store().find(material)->path == root / L"Library/Secondary.tasset",
            "Metadata discovery must include the secondary authored root.");
    expect_failure([&] { scene::create_native_project(root / L"unsafe/X.tproject", "Unsafe", {{L"Bulk"}, {}}); }, "separate");
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        if (argc != 2)
            throw std::invalid_argument("Expected the test scratch directory.");
        check_project_slots(argv[1]);
        check_configurable_roots(argv[1]);
        run(argv[1]);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
