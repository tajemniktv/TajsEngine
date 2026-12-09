#include "tests/support/environment.h"
#include "engine/assets/native_asset_store.h"
#include "engine/scene/components.h"
#include "engine/scene/render_world.h"
#include "engine/project/native_project.h"
#include "engine/project/project_authoring.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {

namespace fs = std::filesystem;
namespace assets = tajs::assets;
namespace scene = tajs::scene;

using tajs::test::require;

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
    level.patch<scene::StaticMeshComponent>(entity_id, [](auto& component) { component.visible = false; });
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
                                           ref.path == saved.path && ref.entity == entity_id && ref.entity_name == "Closed placement" &&
                                           ref.property == "Static Mesh";
                                }) &&
            std::ranges::any_of(
                references, [&](const auto& ref) { return ref.kind == scene::ProjectReferenceKind::Asset && ref.owner == composition; }),
        "Project reference queries must include closed Levels and compositions without loading bulk.");
    const scene::LevelDocument removed;
    const std::array           removal_draft{scene::ProjectLevelDraft{saved.level.id, saved.level.name, saved.path, &removed}};
    const auto                 draft_refs = scene::find_project_references(&project, mesh, &baseline, removal_draft);
    require(draft_refs.size() == 1 && draft_refs.front().owner == composition,
            "The active draft must replace its saved Level in project reference results.");
    const auto       other_level = assets::new_asset_id();
    const std::array open_drafts{scene::ProjectLevelDraft{saved.level.id, "Edited", saved.path, &level},
                                 scene::ProjectLevelDraft{other_level, "Unsaved", {}, &level}};
    const auto       active_refs = scene::find_project_references(&project, material, &baseline, open_drafts);
    for (auto const owner : {saved.level.id, other_level}) {
        require(std::ranges::any_of(active_refs,
                                    [&](const auto& ref) {
                                        return ref.kind == scene::ProjectReferenceKind::Level && ref.owner == owner &&
                                               ref.entity == entity_id && ref.entity_name == "Closed placement" &&
                                               ref.property == "Material slot panel";
                                    }),
                "References must identify their owning draft when entity IDs overlap across Levels.");
    }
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
                persisted.level.document.record_at(0).components.static_mesh->materials.front().slot == "insert",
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
    project.write(assets_to_save, std::span(&level_write, 1));

    auto                           duplicate_catalog = store.load_catalog();
    const auto                     copy = duplicate_catalog.duplicate(mesh, "Triangle copy");
    const assets::NativeAssetWrite create_copy{.record = *duplicate_catalog.find(copy), .expected_revision = {}, .path = {}};
    project.write(std::span(&create_copy, 1));
    require(copy != mesh && store.load(copy).dependencies() == std::vector{material},
            "Duplicate did not get its own identity with the same material reference.");
    const auto old_path = store.find(mesh)->path;
    auto       moved_mesh = store.load(mesh);
    ++moved_mesh.revision;
    const assets::NativeAssetWrite move_mesh{
        .record = std::move(moved_mesh), .expected_revision = 1, .path = root / L"Content/Moved" / old_path.filename()};
    project.write(std::span(&move_mesh, 1));
    require(!fs::exists(old_path) && fs::exists(store.find(mesh)->path), "Move only changed index metadata.");
    expect_failure([&] { project.write(std::span(&move_mesh, 1)); }, "revision");
    const assets::NativeAssetDelete delete_material{.id = material, .expected_revision = 1};
    expect_failure([&] { project.write({}, {}, std::span(&delete_material, 1)); }, "refer");
    const assets::NativeAssetDelete delete_mesh{.id = mesh, .expected_revision = 2};
    expect_failure([&] { project.write({}, {}, std::span(&delete_mesh, 1)); }, "level refers");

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
    const auto placement = std::ranges::find_if(opened.document.entities(), [&](scene::EntityId id) {
        return opened.document.get<scene::NameComponent>(id).value == "Placed triangle";
    });
    const auto evaluated = scene::extract_render_world(opened.document, opened.assets);
    require(placement != opened.document.entities().end() && evaluated.sections.size() == 1 &&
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
    scene::set_material_slot(revised_level.document, *placement, "surface", material);
    const auto revised_write = reopened.level_write(authored.path, revised_level, &authored);
    const auto revised_mesh = assets::NativeAssetWrite{updated, 2, {}};
    reopened.write(std::span(&revised_mesh, 1), std::span(&revised_write, 1));
    const auto  final = scene::open_level(descriptor);
    const auto  final_world = scene::extract_render_world(final.document, final.assets);
    const auto* entity = final.document.try_get<scene::StaticMeshComponent>(*placement);
    require(entity && entity->materials.front().slot == "surface" && final_world.sections.size() == 1,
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
    scene::remove_entity(removed_level.document, *placement);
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
                scene::extract_render_world(restored.document, restored.assets).sections.size() == 1,
            "Restoring an authored revision should bring back its stable asset identity with a newer saved revision.");
}

void check_configurable_roots(const fs::path& base) {
    const auto root = base / (L"layout-" + fs::path(assets::asset_id_string(assets::new_asset_id())).wstring());
    const auto descriptor = root / "Layout.tproject";
    scene::create_native_project(descriptor, "Custom layout", {{L"Game", L"Library"}, L"Game/Worlds"});
    scene::NativeProject project(descriptor);
    require(project.startup_level() == root / L"Game/Worlds/Main.tlevel", "Startup Level must resolve through the authored roots.");
    assets::AssetDatabase          database;
    const auto                     material = database.create("Secondary material", assets::MaterialAsset{});
    const assets::NativeAssetWrite write{*database.find(material), std::nullopt, root / L"Library/Secondary.tasset"};
    project.write(std::span(&write, 1));
    scene::NativeProject reopened(descriptor);
    require(reopened.asset_store().find(material) && reopened.asset_store().find(material)->path == root / L"Library/Secondary.tasset",
            "Metadata discovery must include the secondary authored root.");
    auto const saved_assets = reopened.asset_store().load_catalog();
    auto       drafts = saved_assets;
    drafts.move(material, reopened.asset_store().asset_folder(root / L"Game/Art"));
    auto revisions = scene::project_asset_revisions(reopened);
    scene::write_project_changes(reopened, saved_assets, drafts, revisions);
    require(reopened.asset_store().find(material)->path == root / L"Game/Art/Secondary.tasset",
            "A staged asset move from the secondary root lost the selected primary root.");
    auto copied = drafts;
    copied.move(material, reopened.asset_store().asset_folder(root / L"Library/Art"));
    auto const copy = copied.duplicate(material, "Secondary copy");
    scene::write_project_changes(reopened, drafts, copied, revisions);
    require(reopened.asset_store().find(material)->path == root / L"Library/Art/Secondary.tasset" &&
                reopened.asset_store().find(copy)->path == root / L"Library/Art/Secondary copy.tasset",
            "A staged move or duplicate lost its secondary root.");
    expect_failure([&] { scene::create_native_project(root / L"unsafe/X.tproject", "Unsafe", {{L"Bulk"}, {}}); }, "separate");
}

void check_level_file_operations(fs::path const& base) {
    auto const root = fs::absolute(base / fs::path(assets::asset_id_string(assets::new_asset_id())));
    auto const descriptor = root / L"Study.tproject";
    scene::create_native_project(descriptor, "Level organization", {{L"Content", L"Library"}, L"Maps"});
    scene::NativeProject project(descriptor);
    auto const           original = project.read_level(project.startup_level());
    require(original.path == root / L"Maps/Main.tlevel", "The separate Levels mount was ignored.");

    auto const duplicate_id_path = root / L"Maps/Repeated identity.tlevel";
    auto const duplicate_id = project.level_write(duplicate_id_path, original.level);
    expect_failure([&] { project.write({}, std::span(&duplicate_id, 1)); }, "duplicate a native Level identity");
    const tajs::project::NativeDocumentWrite orphan_startup{
        .path = {}, .expected_contents = original.contents, .contents = {}, .previous_path = original.path};
    expect_failure([&] { project.write({}, std::span(&orphan_startup, 1)); }, "Choose a saved Level");
    require(!fs::exists(duplicate_id_path) && project.startup_level() == original.path,
            "A rejected project transaction must leave the descriptor and startup Level intact.");

    assets::AssetDatabase const catalog;
    auto                        revisions = scene::project_asset_revisions(project);
    auto const                  publish = [&](scene::PreparedLevelSave prepared) {
        scene::write_project_changes(project, catalog, catalog, revisions, std::span(&prepared.write, 1U));
        return prepared.take_snapshot();
    };
    auto const copy_path = root / L"Content/Example/Copy.tlevel";
    auto const copy = publish(scene::prepare_level_duplicate(project, original, copy_path));
    require(copy.level.id != original.level.id && copy.level.name == "Copy" &&
                copy.level.document.size() == original.level.document.size() &&
                project.read_level(original.path).contents == original.contents,
            "Duplicating a Level must copy its authored graph and leave the source intact.");
    expect_failure([&] { static_cast<void>(publish(scene::prepare_level_duplicate(project, original, copy_path))); }, "already exists");
    expect_failure([&] { static_cast<void>(scene::prepare_level_duplicate(project, original, root / L"Sources/Hidden.tlevel")); },
                   "content or Levels root");

    auto const move_path = root / L"Library/Nested/Stage.tlevel";
    auto const moved = publish(scene::prepare_level_relocation(project, original, move_path));
    require(moved.level.id == original.level.id && moved.level.name == original.level.name &&
                moved.level.revision == original.level.revision + 1 && project.startup_level() == move_path && !fs::exists(original.path),
            "Moving a Level must preserve its displayed name, identity, and startup designation.");
    auto const stale_target = root / L"Maps/Stale.tlevel";
    expect_failure([&] { static_cast<void>(publish(scene::prepare_level_duplicate(project, original, stale_target))); },
                   "changed since editing began");
    expect_failure([&] { static_cast<void>(publish(scene::prepare_level_relocation(project, original, stale_target))); },
                   "changed since editing began");
    expect_failure([&] { project.delete_level(original, copy.level.id); }, "changed since editing began");
    require(!fs::exists(stale_target) && project.startup_level() == move_path && fs::exists(copy_path),
            "A stale operation changed a Level or its project's startup selection.");

    auto const rename_path = move_path.parent_path() / L"stage.tlevel";
    auto const renamed = publish(scene::prepare_level_relocation(project, moved, rename_path, "Renamed Level"));
    require(renamed.level.id == original.level.id && project.startup_level().filename() == L"stage.tlevel" &&
                project.read_level(rename_path).level.name == "Renamed Level",
            "A case-only file rename must keep the native ID and update the display name.");
    expect_failure([&] { project.delete_level(renamed); }, "Choose a replacement");
    expect_failure([&] { project.delete_level(renamed, assets::new_asset_id()); }, "Choose a saved Level");
    project.delete_level(renamed, copy.level.id);
    scene::NativeProject reopened(descriptor);
    require(project.startup_level() == copy_path && reopened.startup_level() == copy_path && !fs::exists(rename_path) &&
                reopened.levels().size() == 1U,
            "Startup Level replacement and deletion must publish together and reopen consistently.");
}

void check_content_folder_relocation(fs::path const& base) {
    auto const root = fs::absolute(base / fs::path(assets::asset_id_string(assets::new_asset_id())));
    auto const descriptor = root / L"Study.tproject";
    scene::create_native_project(descriptor, "Folder organization", {{L"Content", L"Library"}, L"Maps"});
    scene::NativeProject  project(descriptor);
    auto const            source = root / L"Content/Group";
    auto const            destination = root / L"Library/Relocated";
    auto const            initial = project.read_level(project.startup_level());
    assets::AssetDatabase catalog;
    auto const            mesh = catalog.create(
        "Mesh", assets::StaticMeshAsset{.primitives = {{.mesh = triangle(), .slot = 0}}, .slots = {{.name = "Surface", .id = "surface"}}});
    auto prepared = scene::prepare_level_relocation(project, initial, source / L"Main.tlevel");
    static_cast<void>(scene::place_mesh(prepared.level.document, mesh, "Shared mesh"));
    prepared.write.contents = scene::encode_native_level(prepared.level);
    assets::NativeAssetWrite const publish_mesh{*catalog.find(mesh), std::nullopt, source / L"Sub/Mesh.tasset"};
    auto&                          store = project.asset_store();
    project.write(std::span(&publish_mesh, 1), std::span(&prepared.write, 1));
    auto const opened = prepared.take_snapshot();
    std::array opened_levels{&opened};
    write_text(source / L"Sub/notes.txt", "ordinary file");
    static_cast<void>(fs::create_directory(root / L"Library"));
    static_cast<void>(fs::create_directory(root / L"Library/Occupied"));

    expect_failure([&] { project.relocate_content_folder(source, root / L"Library/Occupied"); }, "unused name");
    expect_failure([&] { project.relocate_content_folder(source, source / L"Sub/Recurse"); }, "inside itself");
    expect_failure([&] { project.relocate_content_folder(source, root / L"Maps/Undiscoverable"); }, "inside the project content roots");
    expect_failure([&] { project.relocate_content_folder(root / L"Maps", root / L"Library/Not Maps"); }, "configured Levels root");
    auto stale = opened;
    stale.contents.push_back(' ');
    std::array stale_levels{static_cast<scene::NativeLevelSnapshot const*>(&stale)};
    expect_failure([&] { project.relocate_content_folder(source, destination, stale_levels); }, "changed on disk");
    require(fs::exists(opened.path) && !fs::exists(destination), "A rejected folder relocation changed project files.");

    auto const revision = store.load(mesh).revision;
    project.relocate_content_folder(source, destination, opened_levels);
    auto const current = project.read_level(project.startup_level());
    require(!fs::exists(source) && current.path == destination / L"Main.tlevel" && current.contents == opened.contents &&
                current.level.id == initial.level.id && store.find(mesh)->path == destination / L"Sub/Mesh.tasset" &&
                store.load(mesh).revision == revision,
            "Moving a mixed folder must preserve Level bytes, asset revisions and startup identity while rebasing registry paths.");
    std::ifstream notes(destination / L"Sub/notes.txt");
    std::string   first_line;
    std::getline(notes, first_line);
    require(first_line == "ordinary file", "Moving a mixed folder must also preserve its ordinary files.");
    notes.close();

    auto const case_only = destination.parent_path() / L"relocated";
    project.relocate_content_folder(destination, case_only);
    auto const reopened = scene::open_level(descriptor);
    require(store.find(mesh)->path == case_only / L"Sub/Mesh.tasset" && project.startup_level() == case_only / L"Main.tlevel" &&
                scene::extract_render_world(reopened.document, reopened.assets).sections.size() == 1,
            "A case-only folder rename must still reopen using the same mesh and Level identity.");
}

} // namespace

TEST(AssetsNativeTransactions, ProjectSlots) {
    tajs::test::TestDirectory temp;
    check_project_slots(temp.path());
}

TEST(AssetsNativeTransactions, ConfigurableRoots) {
    tajs::test::TestDirectory temp;
    check_configurable_roots(temp.path());
}

TEST(AssetsNativeTransactions, LevelFileOperations) {
    tajs::test::TestDirectory temp;
    check_level_file_operations(temp.path());
}

TEST(AssetsNativeTransactions, ContentFolderRelocation) {
    tajs::test::TestDirectory temp;
    check_content_folder_relocation(temp.path());
}

TEST(AssetsNativeTransactions, Run) {
    tajs::test::TestDirectory temp;
    run(temp.path());
}
