#include "tests/support/environment.h"
#include "engine/assets/native_asset_store.h"
#include "engine/entity_graph/native_graph_json.h"
#include "engine/project/native_project.h"
#include "engine/project/project_authoring.h"
#include "engine/scene/components.h"
#include "engine/scene/scene_instances.h"
#include "engine/scene/render_world.h"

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

void check_legacy_scene_upgrade(fs::path const& root) {
    using tajs::document_json::Json;
    auto const descriptor = root / L"Lab.tproject";
    auto const source_path = root / L"Content/Streetlamp.tasset";
    auto const relay_path = root / L"Content/Mount.tasset";
    auto const host_path = root / L"Maps/Campus.tlevel";
    auto const destination = root / L"Content/Scenes/Campus.tscene";
    auto const upgraded_source_path = root / L"Content/Streetlamp.tscene";
    fs::create_directories(host_path.parent_path());
    fs::create_directories(destination.parent_path());

    scene::ProjectRenderSettings settings;
    settings.values.ao_radius = 1.25F;
    assets::AssetRecord source{
        .id = assets::new_asset_id(),
        .name = "Streetlamp",
        .folder = {},
        .source = root / L"Sources/streetlamp.glb",
        .source_key = "scene/streetlamp",
        .revision = 7,
        .payload = {},
        .import_provenance = assets::ImportProvenance{
            .group = assets::new_asset_id(), .importer = "gltf", .fingerprint = {}, .original_source = root / L"Sources/streetlamp.glb"}};
    scene::SceneDocument source_graph;
    scene::EntityRecord  camera_entity{.name = "Camera", .position = {2, 0, 0}};
    camera_entity.components.camera = scene::CameraComponent{};
    auto const          camera = source_graph.insert(std::move(camera_entity));
    scene::EntityRecord bulb_entity{.name = "Bulb", .position = {0, 3, 0}, .parent = camera};
    bulb_entity.components.light = scene::LightComponent{};
    auto const bulb = source_graph.insert(std::move(bulb_entity));
    source.payload = std::make_shared<assets::AssetPayload const>(assets::SceneAsset{source_graph});
    auto old_instance_keys = [](Json& graph) {
        graph["schema_version"] = 3U;
        for (auto& entity : graph.at("entities")) {
            if (auto link = entity.find("scene_instance"); link != entity.end()) {
                auto composition = std::move(*link);
                entity.erase(link);
                if (auto overrides = composition.find("overrides"); overrides != composition.end()) {
                    for (auto& entry : *overrides) {
                        for (auto& key : entry.at("path")) {
                            auto id = std::move(key.at("scene"));
                            key.erase("scene");
                            key["composition"] = std::move(id);
                        }
                    }
                }
                entity["composition"] = std::move(composition);
            }
        }
    };
    auto legacy_manifest = [&](assets::AssetRecord const& record) {
        auto value = Json::parse(assets::encode_native_asset(record, root));
        value["kind"] = "composition";
        value["payload"].erase("settings");
        old_instance_keys(value["payload"]["graph"]);
        return value.dump(2);
    };
    auto const source_contents = legacy_manifest(source);
    write_text(source_path, source_contents);

    scene::SceneDocument relay_graph;
    auto const           mount =
        relay_graph.insert({.name = "Mount origin", .position = {5, 0, 0}, .composition = scene::LinkedSceneInstance{.source = source.id}});
    assets::AssetRecord const relay{.id = assets::new_asset_id(),
                                    .name = "Mount",
                                    .folder = {},
                                    .source = {},
                                    .source_key = {},
                                    .revision = 2,
                                    .payload = std::make_shared<assets::AssetPayload const>(assets::SceneAsset{relay_graph}),
                                    .import_provenance = {}};
    write_text(relay_path, legacy_manifest(relay));

    scene::SceneDocument host;
    scene::EntityRecord  first_placement{.name = "Walkway lamp", .position = {10, 0, 0}};
    first_placement.components.camera = scene::CameraComponent{.vertical_fov_degrees = 48};
    first_placement.composition = scene::LinkedSceneInstance{
        .source = relay.id, .overrides = {{{{relay.id, mount}, {source.id, bulb}}, {{"/components/light/intensity", "37"}}}}};
    auto const first = host.insert(std::move(first_placement));
    auto const second =
        host.insert({.name = "Garden lamp", .position = {24, 0, 0}, .composition = scene::LinkedSceneInstance{.source = relay.id}});
    auto const marker = host.insert({.name = "Local marker", .position = {0, 1, 0}, .parent = first});
    host.active_camera = first;
    auto const host_id = assets::new_asset_id();
    auto       host_graph = scene::native_graph_json::encode(host);
    old_instance_keys(host_graph);
    auto const host_contents = Json{{"format", "tajs-level"},
                                    {"schema_version", 1U},
                                    {"id", assets::asset_id_string(host_id)},
                                    {"name", "Campus"},
                                    {"revision", 9U},
                                    {"graph", std::move(host_graph)},
                                    {"settings", scene::native_graph_json::encode_scene_settings(host)}}
                                   .dump(2);
    write_text(host_path, host_contents);
    auto const project_id = assets::new_asset_id();
    auto const project_contents = Json{{"schema_version", 2U},
                                       {"kind", "project"},
                                       {"id", assets::asset_id_string(project_id)},
                                       {"name", "Campus"},
                                       {"levels_root", "Maps"},
                                       {"startup_level", assets::asset_id_string(host_id)},
                                       {"render_settings", Json::parse(scene::encode_render_settings(settings.values))}}
                                      .dump(2);
    write_text(descriptor, project_contents);

    expect_failure([&] { scene::NativeProject ordinary(descriptor); }, "explicit Scene upgrade");
    auto const dry_run = scene::upgrade_scenes(descriptor, false);
    require(dry_run.size() == 3 && !fs::exists(upgraded_source_path) && !fs::exists(destination) &&
                read_text(source_path) == source_contents && read_text(descriptor) == project_contents,
            "A Scene upgrade preview must preserve the project files.");

    assets::AssetRecord occupant{.id = assets::new_asset_id(),
                                 .name = "Occupant",
                                 .folder = {},
                                 .source = {},
                                 .source_key = {},
                                 .payload = std::make_shared<assets::AssetPayload const>(assets::SceneAsset{}),
                                 .import_provenance = {}};
    auto const          occupant_bytes = assets::encode_native_asset(occupant, root);
    write_text(destination, occupant_bytes);
    expect_failure([&] { static_cast<void>(scene::upgrade_scenes(descriptor, true)); }, "destination already exists");
    require(read_text(descriptor) == project_contents && read_text(host_path) == host_contents &&
                read_text(source_path) == source_contents && read_text(destination) == occupant_bytes && !fs::exists(upgraded_source_path),
            "A Scene upgrade collision must preserve every input file.");
    fs::remove(destination);

    require(scene::upgrade_scenes(descriptor, true).size() == 3, "The Scene upgrade should publish three conversions together.");
    scene::NativeProject project(descriptor);
    auto const           opened = scene::open_scene(descriptor);
    auto const           saved_host = project.read_scene(project.startup_scene());
    auto const           saved_source = project.read_scene(upgraded_source_path);
    require(project.descriptor().id == project_id && project.descriptor().startup_scene == host_id &&
                project.startup_scene() == destination && saved_host.revision == 9 && project.scenes().size() == 3 &&
                opened.render_settings.ao_radius == 1.25F && !fs::exists(host_path) && !fs::exists(source_path),
            "Upgrade must preserve the project, startup identity, revision and settings.");
    require(saved_source.id == source.id && saved_source.revision == source.revision && saved_source.source == source.source &&
                saved_source.source_key == source.source_key && saved_source.import_provenance == source.import_provenance,
            "Upgrade must preserve the source identity and import metadata.");
    require(scene::upgrade_scenes(descriptor, true).empty(), "An already upgraded project must be a no-op.");
    require(opened.document.contains(first) && opened.document.contains(second) && opened.document.record(marker).parent == first,
            "Upgrade must preserve authored placement and local child IDs.");
    auto        resolved = scene::resolve_scene_instances(opened.document, opened.assets);
    auto const* selected = scene::scene_origin(resolved, opened.document.active_camera);
    require(selected && selected->instance == first && selected->path.size() == 2 &&
                resolved.graph.get<scene::CameraComponent>(selected->entity).vertical_fov_degrees == 48,
            "A camera selection must follow the migrated legacy root and keep its local camera component.");
    auto const source_bulb = [&](scene::ResolvedSceneGraph const& result, scene::EntityId const instance) {
        auto const match = std::ranges::find_if(result.origins, [&](auto const& origin) {
            return origin.instance == instance && origin.path.size() == 2 && origin.path.back().entity == bulb;
        });
        require(match != result.origins.end(), "The nested bulb origin must survive the Scene upgrade.");
        return match->entity;
    };
    auto const first_bulb = source_bulb(resolved, first);
    auto const second_bulb = source_bulb(resolved, second);
    auto const position = [&](scene::ResolvedSceneGraph const& result, scene::EntityId const entity) {
        scene::EntityTransforms const transforms(result.graph);
        DirectX::XMFLOAT3             value;
        DirectX::XMStoreFloat3(&value, transforms.world(transforms.index(entity).value()).r[3]);
        return value;
    };
    require(position(resolved, first_bulb).x == 10 && position(resolved, first_bulb).y == 3 && position(resolved, second_bulb).x == 24 &&
                resolved.graph.get<scene::LightComponent>(first_bulb).properties.intensity == 37 &&
                resolved.graph.get<scene::LightComponent>(second_bulb).properties.intensity == 120,
            "A merged legacy root's source pose must not move either instance, and the override must stay local.");
    auto local = opened.document;
    require(scene::revert_scene_overrides(local, opened.assets, first), "The migrated local override should be revertible.");
    auto const reverted = scene::resolve_scene_instances(local, opened.assets);
    require(position(reverted, first_bulb).x == 10 && reverted.graph.get<scene::LightComponent>(first_bulb).properties.intensity == 120 &&
                reverted.graph.get<scene::CameraComponent>(local.active_camera).vertical_fov_degrees == 48,
            "Revert must restore the source property without changing the migrated placement or its local components.");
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

TEST(AssetsNativeTransactions, LegacySceneUpgrade) {
    tajs::test::TestDirectory temp;
    check_legacy_scene_upgrade(temp.path());
}
