#include "tests/support/environment.h"
#include "engine/assets/native_asset_store.h"
#include "engine/platform/native_file_transaction.h"
#include "engine/platform/parallel_files.h"
#include "engine/project/native_project.h"
#include "engine/project/project_authoring.h"
#include "engine/scene/components.h"
#include "engine/scene/render_world.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {

namespace fs = std::filesystem;
namespace assets = tajs::assets;
namespace scene = tajs::scene;

using tajs::test::require;
using tajs::project::native_files::read_text;

scene::SceneDocument const& graph(assets::AssetRecord const& record) { return record.get<assets::SceneAsset>()->graph; }

assets::AssetRecord edited_scene(assets::AssetRecord const& record, scene::SceneDocument document) {
    auto edit = record;
    ++edit.revision;
    edit.payload = std::make_shared<assets::AssetPayload const>(assets::SceneAsset{std::move(document)});
    edit.deferred_payload.reset();
    return edit;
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
    const auto            closed_path = root / L"Content/Scenes/Closed.tscene";
    assets::AssetDatabase authored;
    const auto            material = authored.create("Finish", assets::MaterialAsset{});
    const auto            mesh = authored.create("Frame", assets::StaticMeshAsset{{{triangle(), 0}}, {{"Panel", material, "panel", {}}}});
    scene::SceneDocument  level;
    const auto            entity_id = scene::place_mesh(level, mesh, "Closed placement");
    scene::set_material_slot(level, entity_id, "panel", material);
    level.patch<scene::StaticMeshComponent>(entity_id, [](auto& component) { component.visible = false; });
    const auto assembly = authored.create("Assembly", assets::SceneAsset{level});
    const auto closed = authored.create("Closed", assets::SceneAsset{level});
    auto       revisions = scene::project_asset_revisions(project);
    std::array writes{assets::NativeAssetWrite{*authored.find(material), {}, {}}, assets::NativeAssetWrite{*authored.find(mesh), {}, {}},
                      assets::NativeAssetWrite{*authored.find(assembly), {}, {}},
                      assets::NativeAssetWrite{*authored.find(closed), {}, closed_path}};
    project.write(writes);
    auto       baseline = project.asset_store().load_catalog();
    auto const saved = project.read_scene(closed_path);
    auto const saved_contents = read_text(closed_path);
    revisions = scene::project_asset_revisions(project);

    fs::rename(root / L"Bulk", root / L"offline-bulk");
    const auto references = scene::find_project_references(&project, mesh);
    require(references.size() == 2 &&
                std::ranges::any_of(references,
                                    [&](const auto& ref) {
                                        return ref.kind == scene::ProjectReferenceKind::Scene && ref.owner == closed &&
                                               ref.path == closed_path && ref.entity == entity_id &&
                                               ref.entity_name == "Closed placement" && ref.property == "Static Mesh";
                                    }) &&
                std::ranges::any_of(
                    references, [&](const auto& ref) { return ref.kind == scene::ProjectReferenceKind::Scene && ref.owner == assembly; }),
            "Project reference queries must include closed Levels and compositions without loading bulk.");
    fs::rename(root / L"offline-bulk", root / L"Bulk");
    auto drafts = baseline;
    drafts.replace(closed, assets::SceneAsset{});
    const auto draft_refs = scene::find_project_references(&project, mesh, &drafts);
    require(draft_refs.size() == 1 && draft_refs.front().owner == assembly,
            "The active draft must replace its saved Scene in project reference results.");
    drafts.replace(closed, assets::SceneAsset{level});
    auto const other_scene = drafts.create("Unsaved", assets::SceneAsset{level});
    auto const active_refs = scene::find_project_references(&project, material, &drafts);
    for (auto const owner : {closed, other_scene}) {
        require(std::ranges::any_of(active_refs,
                                    [&](const auto& ref) {
                                        return ref.kind == scene::ProjectReferenceKind::Scene && ref.owner == owner &&
                                               ref.entity == entity_id && ref.entity_name == "Closed placement" &&
                                               ref.property == "Material slot panel";
                                    }),
                "References must identify their owning draft when entity IDs overlap across Levels.");
    }

    auto invalid_material = level;
    scene::set_material_slot(invalid_material, entity_id, "panel", mesh);
    assets::NativeAssetWrite const invalid{edited_scene(saved, std::move(invalid_material)), saved.revision, {}};
    expect_failure([&] { project.write(std::span(&invalid, 1)); }, "needs a Material or Material Instance");

    auto revised = baseline;
    auto changed_mesh = *revised.find(mesh)->get<assets::StaticMeshAsset>();
    changed_mesh.slots.front().id = "insert";
    revised.replace(mesh, std::move(changed_mesh));
    expect_failure([&] { scene::write_project_changes(project, baseline, revised, revisions); }, "Assembly.tscene");

    auto repaired = level;
    scene::set_material_slot(repaired, entity_id, "panel", {});
    scene::set_material_slot(repaired, entity_id, "insert", material);
    revised.replace(assembly, assets::SceneAsset{repaired});
    expect_failure([&] { scene::write_project_changes(project, baseline, revised, revisions); }, "Closed.tscene");
    std::array const invalid_batch{assets::NativeAssetWrite{*revised.find(mesh), baseline.find(mesh)->revision, {}},
                                   assets::NativeAssetWrite{*revised.find(assembly), baseline.find(assembly)->revision, {}},
                                   assets::NativeAssetWrite{edited_scene(saved, level), saved.revision, {}}};
    expect_failure([&] { project.write(invalid_batch); }, "Material slot 'panel'");
    require(revisions.at(mesh) == 1 && revisions.at(assembly) == 1 &&
                project.asset_store().find(mesh)->metadata.mesh_slots == std::vector<std::string>{"panel"} &&
                project.asset_store().find(assembly)->metadata.slot_references.front().slot == "panel" &&
                read_text(closed_path) == saved_contents,
            "A rejected slot transaction must leave the previous assets, Scenes and revisions intact.");

    revised.replace(closed, assets::SceneAsset{repaired});
    scene::write_project_changes(project, baseline, revised, revisions);
    scene::NativeProject reopened(descriptor);
    auto const           persisted = reopened.read_scene(closed_path);
    require(persisted.revision == saved.revision + 1 &&
                reopened.asset_store().find(mesh)->metadata.mesh_slots == std::vector<std::string>{"insert"} &&
                reopened.asset_store().find(assembly)->metadata.slot_references.front().slot == "insert" &&
                graph(persisted).record_at(0).components.static_mesh->materials.front().slot == "insert",
            "A single save must be able to replace a slot and repair its Scene assignments together.");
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
    auto const            scene_path = project.startup_scene();
    auto const            initial = project.read_scene(scene_path);
    auto                  edited = graph(initial);
    scene::place_mesh(edited, mesh, "Placed triangle");
    const std::array assets_to_save{
        assets::NativeAssetWrite{*draft.find(material), std::nullopt, {}},
        assets::NativeAssetWrite{*draft.find(mesh), std::nullopt, {}},
        assets::NativeAssetWrite{edited_scene(initial, std::move(edited)), initial.revision, {}},
    };
    project.write(assets_to_save);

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
    expect_failure([&] { project.write({}, {}, std::span(&delete_mesh, 1)); }, "refer");

    const auto published = store.find(mesh)->path;
    const auto journal = root / L".tajs-native-transaction";
    fs::create_directory(journal);
    const auto        relative = published.lexically_relative(root).generic_string();
    const std::string signature = "tajs_native_transaction 1\n";
    const auto        replacement = "\"" + relative + "\" \"" + relative + "\"";
    const auto        removed = store.find(copy)->path;
    const auto        journal_deletion = "\"" + removed.lexically_relative(root).generic_string() + "\" \"\"\n";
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

    write_text(journal / L"journal", signature + replacement + "\n" + journal_deletion + addition);

    scene::NativeProject reopened(descriptor);
    require(!fs::exists(journal) && !fs::exists(root / L"Content/Partial.tasset") && fs::exists(removed) &&
                reopened.asset_store().load(mesh).revision == 2,
            "Reopening did not recover an interrupted multi-file save.");

    fs::create_directory(journal);
    write_text(journal / L"committed", "committed\n");
    write_text(journal / L"old-0", "obsolete backup");
    reopen();
    require(!fs::exists(journal), "Reopening did not finish cleaning up a committed transaction.");
    const auto opened = scene::open_scene(descriptor);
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
    auto authored = reopened.read_scene(scene_path);
    auto revised_scene = graph(authored);
    scene::set_material_slot(revised_scene, *placement, "surface", material);
    std::array const revisions_to_write{assets::NativeAssetWrite{updated, 2, {}},
                                        assets::NativeAssetWrite{edited_scene(authored, std::move(revised_scene)), authored.revision, {}}};
    reopened.write(revisions_to_write);
    const auto  final = scene::open_scene(descriptor);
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

    const auto saved_assets = reopened_store.load_catalog();
    auto       removed_assets = saved_assets;
    expect_failure([&] { removed_assets.erase(mesh); }, "refer");

    auto const saved_scene = reopened.read_scene(scene_path);
    auto       removed_scene = graph(saved_scene);
    scene::remove_entity(removed_scene, *placement);
    const auto                     deletion = assets::NativeAssetDelete{mesh, saved_assets.find(mesh)->revision};
    assets::NativeAssetWrite const removal{edited_scene(saved_scene, std::move(removed_scene)), saved_scene.revision, {}};
    reopened.write(std::span(&removal, 1), {}, std::span(&deletion, 1));
    require(!reopened_store.find(mesh), "Removing the final Scene reference in the same save should allow deletion.");

    auto const committed_removal = reopened.read_scene(scene_path);
    auto       restored_mesh = *saved_assets.find(mesh);
    ++restored_mesh.revision;
    std::array const restoration{
        assets::NativeAssetWrite{std::move(restored_mesh), {}, {}},
        assets::NativeAssetWrite{edited_scene(committed_removal, graph(saved_scene)), committed_removal.revision, {}}};
    reopened.write(restoration);
    const auto restored = scene::open_scene(descriptor);
    require(reopened_store.load(mesh).revision == saved_assets.find(mesh)->revision + 1 &&
                scene::extract_render_world(restored.document, restored.assets).sections.size() == 1,
            "Restoring an authored revision should bring back its stable asset identity with a newer saved revision.");
}

void check_configurable_roots(const fs::path& base) {
    const auto root = base / (L"layout-" + fs::path(assets::asset_id_string(assets::new_asset_id())).wstring());
    const auto descriptor = root / "Layout.tproject";
    scene::create_native_project(descriptor, "Custom layout", {{L"Game", L"Library"}});
    scene::NativeProject project(descriptor);
    require(project.startup_scene() == root / L"Game/Scenes/Main.tscene", "Startup Level must resolve through the authored roots.");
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
    expect_failure([&] { scene::create_native_project(root / L"unsafe/X.tproject", "Unsafe", {{L"Bulk"}}); }, "separate");
}

void check_scene_file_operations(fs::path const& base) {
    auto const root = fs::absolute(base / fs::path(assets::asset_id_string(assets::new_asset_id())));
    auto const descriptor = root / L"Study.tproject";
    scene::create_native_project(descriptor, "Scene organization", {{L"Content", L"Library"}});
    scene::NativeProject project(descriptor);
    auto const           original_path = project.startup_scene();
    auto const           original = project.read_scene(original_path);
    auto const           original_bytes = read_text(original_path);

    auto const duplicate_id_path = root / L"Content/Reused identity.tscene";
    auto const duplicate_id = assets::NativeAssetWrite{original, {}, duplicate_id_path};
    expect_failure([&] { project.write(std::span(&duplicate_id, 1)); }, "already exists");
    auto const delete_startup = assets::NativeAssetDelete{original.id, original.revision};
    expect_failure([&] { project.write({}, {}, std::span(&delete_startup, 1)); }, "Choose a saved Scene");
    require(!fs::exists(duplicate_id_path) && project.startup_scene() == original_path,
            "A rejected project transaction must leave the descriptor and startup Scene intact.");

    auto copy = original;
    copy.id = assets::new_asset_id();
    copy.name = "Copy";
    auto const copy_path = root / L"Content/Example/Copy.tscene";
    auto const copy_write = assets::NativeAssetWrite{copy, {}, copy_path};
    project.write(std::span(&copy_write, 1));
    require(graph(project.read_scene(copy_path)).size() == graph(original).size() && read_text(original_path) == original_bytes,
            "Duplicating a Scene must copy its authored graph and leave the source intact.");
    auto another = copy_write;
    another.record.id = assets::new_asset_id();
    another.record.name = "Another";
    expect_failure([&] { project.write(std::span(&another, 1)); }, "already exists");
    another.path = root / L"Sources/Hidden.tscene";
    expect_failure([&] { project.write(std::span(&another, 1)); }, "content root");

    auto const move_path = root / L"Library/Nested/Stage.tscene";
    auto       moved = original;
    ++moved.revision;
    auto const move_write = assets::NativeAssetWrite{moved, original.revision, move_path};
    project.write(std::span(&move_write, 1));
    require(project.read_scene(move_path).id == original.id && project.read_scene(move_path).name == original.name &&
                project.startup_scene() == move_path && !fs::exists(original_path),
            "Moving a Scene must preserve its displayed name, identity, and startup designation.");
    expect_failure([&] { project.write(std::span(&move_write, 1)); }, "revision");
    expect_failure([&] { project.delete_scene(delete_startup, copy.id); }, "revision");
    require(project.startup_scene() == move_path && fs::exists(copy_path),
            "A stale operation changed a Scene or its project's startup selection.");

    auto const rename_path = move_path.parent_path() / L"stage.tscene";
    auto       renamed = moved;
    renamed.name = "Renamed Scene";
    ++renamed.revision;
    auto const rename_write = assets::NativeAssetWrite{renamed, moved.revision, rename_path};
    project.write(std::span(&rename_write, 1));
    require(project.startup_scene().filename() == L"stage.tscene" && project.read_scene(rename_path).id == original.id &&
                project.read_scene(rename_path).name == "Renamed Scene",
            "A case-only file rename must keep the native ID and update the display name.");
    auto const deletion = assets::NativeAssetDelete{renamed.id, renamed.revision};
    expect_failure([&] { project.delete_scene(deletion); }, "Choose a replacement");
    expect_failure([&] { project.delete_scene(deletion, assets::new_asset_id()); }, "Choose a saved Scene");
    project.delete_scene(deletion, copy.id);
    scene::NativeProject reopened(descriptor);
    require(project.startup_scene() == copy_path && reopened.startup_scene() == copy_path && !fs::exists(rename_path) &&
                reopened.scenes().size() == 1U,
            "Startup Scene replacement and deletion must publish together and reopen consistently.");
}

void check_content_folder_relocation(fs::path const& base) {
    auto const root = fs::absolute(base / fs::path(assets::asset_id_string(assets::new_asset_id())));
    auto const descriptor = root / L"Study.tproject";
    scene::create_native_project(descriptor, "Folder organization", {{L"Content", L"Library"}});
    scene::NativeProject  project(descriptor);
    auto const            source = root / L"Content/Group";
    auto const            destination = root / L"Library/Relocated";
    auto const            initial = project.read_scene(project.startup_scene());
    assets::AssetDatabase catalog;
    auto const            mesh =
        catalog.create("Mesh", assets::StaticMeshAsset{.primitives = {{.mesh = triangle(), .slot = 0}},
                                                       .slots = {{.name = "Surface", .material = {}, .id = "surface", .source_key = {}}}});
    auto document = graph(initial);
    static_cast<void>(scene::place_mesh(document, mesh, "Shared mesh"));
    auto const       scene_path = source / L"Main.tscene";
    std::array const writes{assets::NativeAssetWrite{*catalog.find(mesh), {}, source / L"Sub/Mesh.tasset"},
                            assets::NativeAssetWrite{edited_scene(initial, std::move(document)), initial.revision, scene_path}};
    auto&            store = project.asset_store();
    project.write(writes);
    auto const opened = read_text(scene_path);
    write_text(source / L"Sub/notes.txt", "ordinary file");
    static_cast<void>(fs::create_directories(root / L"Library/Occupied"));

    expect_failure([&] { project.relocate_content_folder(source, root / L"Library/Occupied"); }, "unused name");
    expect_failure([&] { project.relocate_content_folder(source, source / L"Sub/Recurse"); }, "inside itself");
    expect_failure([&] { project.relocate_content_folder(source, root / L"Maps/Undiscoverable"); }, "inside a project content root");
    expect_failure([&] { project.relocate_content_folder(root / L"Content", root / L"Library/Content"); }, "content root cannot be moved");
    write_text(scene_path, opened + ' ');
    expect_failure([&] { project.relocate_content_folder(source, destination); }, "changed since");
    write_text(scene_path, opened);
    require(fs::exists(scene_path) && !fs::exists(destination), "A rejected folder relocation changed project files.");

    auto const revision = store.load(mesh).revision;
    project.relocate_content_folder(source, destination);
    auto const current = project.read_scene(project.startup_scene());
    require(!fs::exists(source) && project.startup_scene() == destination / L"Main.tscene" &&
                read_text(project.startup_scene()) == opened && current.id == initial.id &&
                store.find(mesh)->path == destination / L"Sub/Mesh.tasset" && store.load(mesh).revision == revision,
            "Moving a mixed folder must preserve Scene bytes, asset revisions and startup identity while rebasing registry paths.");
    require(read_text(destination / L"Sub/notes.txt") == "ordinary file", "Moving a mixed folder must preserve ordinary files.");

    auto const case_only = destination.parent_path() / L"relocated";
    project.relocate_content_folder(destination, case_only);
    auto const reopened = scene::open_scene(descriptor);
    require(store.find(mesh)->path == case_only / L"Sub/Mesh.tasset" && project.startup_scene() == case_only / L"Main.tscene" &&
                scene::extract_render_world(reopened.document, reopened.assets).sections.size() == 1,
            "A case-only folder rename must still reopen using the same mesh and Scene identity.");
}

} // namespace

TEST(AssetsNativeTransactions, ProjectSlots) {
    tajs::test::TestDirectory temp;
    check_project_slots(temp.path());
}

TEST(AssetsNativeTransactions, StagingFailure) {
    expect_failure(
        [] {
            tajs::platform::parallel_files(256, [](std::size_t index) {
                if (index == 42) {
                    throw std::runtime_error("staging failed");
                }
            });
        },
        "staging failed");
}

TEST(AssetsNativeTransactions, RecoverOutOfOrderCreates) {
    namespace files = tajs::project::native_files;
    tajs::test::TestDirectory temp;
    auto const                root = temp.path();
    auto const                transaction = root / files::transaction_directory;
    fs::create_directory(transaction);
    // Simulate interruption after the last move won the race. A different
    // writer occupied the middle destination, so its staged file still exists.
    write_text(transaction / L"journal", "tajs_native_transaction 1\n"
                                         "\"\" \"first.tasset\"\n"
                                         "\"\" \"middle.tasset\"\n"
                                         "\"\" \"last.tasset\"\n");
    write_text(transaction / L"new-0", "pending");
    write_text(transaction / L"new-1", "blocked");
    write_text(root / L"middle.tasset", "external");
    write_text(root / L"last.tasset", "published");
    files::with_transaction_lock(root, [] {});
    EXPECT_FALSE(fs::exists(transaction));
    EXPECT_FALSE(fs::exists(root / L"first.tasset"));
    EXPECT_EQ(read_text(root / L"middle.tasset"), "external");
    EXPECT_FALSE(fs::exists(root / L"last.tasset"));
}

TEST(AssetsNativeTransactions, BatchRollbackAndRetry) {
    namespace files = tajs::project::native_files;
    tajs::test::TestDirectory    temp;
    auto const                   root = fs::absolute(temp.path());
    std::vector<files::FileEdit> edits;
    for (unsigned i = 0; i < 150; ++i) {
        auto const folder = root / (i % 2 == 0 ? L"A" : L"B");
        auto const name = std::to_string(i);
        edits.push_back({{}, folder / (name + ".tasset"), name});
    }
    // Fail during commit after moving the staged siblings into place.
    auto const previous = root / L"old.tasset";
    edits.push_back({previous, {}, {}});
    auto const publish = [&] { files::with_transaction_lock(root, [&] { files::publish_files(root, edits); }); };
    EXPECT_THROW(publish(), fs::filesystem_error);
    EXPECT_FALSE(fs::exists(root / files::transaction_directory));
    for (auto const& edit : edits) {
        if (!edit.destination.empty()) {
            EXPECT_FALSE(fs::exists(edit.destination));
        }
    }

    write_text(previous, "removed");
    publish();
    EXPECT_FALSE(fs::exists(previous));
    EXPECT_FALSE(fs::exists(root / files::transaction_directory));
    for (auto const& edit : edits) {
        if (!edit.destination.empty()) {
            EXPECT_EQ(read_text(edit.destination), edit.contents);
        }
    }
}

TEST(AssetsNativeTransactions, PublishedIndexMatchesRescan) {
    tajs::test::TestDirectory temp;
    auto const                descriptor = temp.path() / L"Publish.tproject";
    assets::AssetDatabase     catalog;
    auto const                startup = catalog.create("Main", assets::SceneAsset{scene::create_default_scene()});
    auto const                old = catalog.create("Original", assets::MaterialAsset{});
    auto const                instance = catalog.create("Variant", assets::MaterialInstanceAsset{.parent = old});
    scene::create_native_project(descriptor, "Publish", catalog, startup);
    scene::NativeProject project(descriptor);
    auto const&          store = project.asset_store();
    auto const           revision = store.find(instance)->metadata.revision;
    auto const           next = catalog.create("New", assets::MaterialAsset{});
    catalog.replace(instance, assets::MaterialInstanceAsset{.parent = next});
    std::array writes{assets::NativeAssetWrite{*catalog.find(next), {}, L"Content/Z/New.tasset"},
                      assets::NativeAssetWrite{*catalog.find(instance), revision, L"Content/A/Moved.tasset"}};
    std::array deletions{assets::NativeAssetDelete{old, store.find(old)->metadata.revision}};
    project.write(writes, {}, deletions);

    scene::NativeProject const reopened(descriptor);
    auto const&                fresh = reopened.asset_store();
    EXPECT_TRUE(project.changed_assets(reopened).empty());
    EXPECT_FALSE(store.find(old));
    EXPECT_TRUE(store.references_to(old).empty());
    EXPECT_EQ(store.references_to(next), std::vector{instance});
    ASSERT_EQ(store.entries().size(), fresh.entries().size());
    for (std::size_t i = 0; i < fresh.entries().size(); ++i) {
        auto const& expected = fresh.entries()[i];
        auto const& actual = store.entries()[i];
        EXPECT_EQ(actual.path, expected.path);
        EXPECT_EQ(actual.metadata.id, expected.metadata.id);
        EXPECT_EQ(actual.missing_dependency, expected.missing_dependency);
        EXPECT_EQ(store.load(actual.metadata.id).revision, expected.metadata.revision);
    }
}

TEST(AssetsNativeTransactions, StartupCatalog) {
    tajs::test::TestDirectory temp;
    auto const                descriptor = temp.path() / L"Startup.tproject";
    scene::create_native_project(descriptor, "Startup");
    auto const            content = temp.path() / L"Content";
    assets::AssetDatabase materials;
    for (int i = 0; i < 150; ++i) {
        auto const name = "Material" + std::to_string(i);
        auto const id = materials.create(name, assets::MaterialAsset{});
        write_text(content / (name + ".tasset"), assets::encode_native_asset(*materials.find(id), temp.path()));
    }

    assets::AssetDatabase      catalog;
    scene::NativeProject const project(descriptor, &catalog);
    auto const                 expected = project.asset_store().load_catalog();
    ASSERT_EQ(catalog.records().size(), expected.records().size());
    ASSERT_EQ(catalog.records().size(), 151U);
    for (std::size_t i = 0; i < catalog.records().size(); ++i) {
        auto const& actual = catalog.records()[i];
        EXPECT_EQ(actual.id, expected.records()[i].id);
        EXPECT_EQ(actual.folder, expected.records()[i].folder);
        EXPECT_EQ(project.asset_store().catalog_path(actual), project.asset_store().find(actual.id)->path);
        EXPECT_TRUE(actual.is_deferred());
    }

    // Launcher and diagnostics can read project settings without inspecting a
    // malformed asset. A full open must still reject it and preserve the snapshot.
    write_text(content / "Material5.tasset", "{");
    EXPECT_EQ(scene::NativeProject::read_descriptor(descriptor).name, "Startup");
    expect_failure([&] { static_cast<void>(scene::NativeProject(descriptor, &catalog)); }, "Material5.tasset");
    auto const* material = materials.find(materials.records()[5].id);
    ASSERT_NE(catalog.find(material->id), nullptr);
    EXPECT_NE(catalog.find(material->id)->get<assets::MaterialAsset>(), nullptr);
    expect_failure([&] { static_cast<void>(project.asset_store().load_catalog()); }, "changed since");
}

TEST(AssetsNativeTransactions, ConfigurableRoots) {
    tajs::test::TestDirectory temp;
    check_configurable_roots(temp.path());
}

TEST(AssetsNativeTransactions, SceneFileOperations) {
    tajs::test::TestDirectory temp;
    check_scene_file_operations(temp.path());
}

TEST(AssetsNativeTransactions, ContentFolderRelocation) {
    tajs::test::TestDirectory temp;
    check_content_folder_relocation(temp.path());
}

TEST(AssetsNativeTransactions, Run) {
    tajs::test::TestDirectory temp;
    run(temp.path());
}
