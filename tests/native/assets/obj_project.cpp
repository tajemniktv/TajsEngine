#include "tests/support/environment.h"
#include "tests/support/fixture_text.h"
#include "engine/assets/native_import.h"
#include "engine/entity_graph/native_graph.h"
#include "engine/platform/image.h"
#include "engine/platform/native_file_transaction.h"
#include "engine/project/project_authoring.h"
#include "engine/scene/scene_instances.h"
#include "engine/scene/render_world.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace tajs;
using namespace tajs::scene;
using Path = std::filesystem::path;

using tajs::test::require;

void write(Path const& path, std::string_view value) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(value.data(), static_cast<std::streamsize>(value.size()));
    output.close();
    require(static_cast<bool>(output), "Could not write OBJ project test source.");
}

void replace(std::string& text, std::string_view before, std::string_view after) {
    auto const index = text.find(before);
    require(index != std::string::npos, "OBJ fixture replacement target is missing.");
    text.replace(index, before.size(), after);
}

bool same_database(assets::AssetDatabase const& a, assets::AssetDatabase const& b) {
    if (a.records().size() != b.records().size()) {
        return false;
    }
    return std::ranges::all_of(a.records(), [&](auto const& record) {
        auto const* match = b.find(record.id);
        return match && same_authored_asset(record, *match);
    });
}

void windows_path_spellings() {
    using namespace project::native_files;
    Path const native = LR"(E:\Models\Chair.obj)";
    Path const generic = L"e:/models/CHAIR.OBJ";
    Path const moved = L"E:/Moved/Chair.obj";
    require(same_path(native, generic) && same_path(L"//Server/Share/Chair.obj", LR"(\\server\share\CHAIR.OBJ)"),
            "Windows path comparison must ignore separator spelling and case for drive and UNC paths.");
    require(!same_path(native, moved) && !same_path(L"E:/Models/../Chair.obj", L"E:/Chair.obj") &&
                !same_path(L"E:Chair.obj", L"E:/Chair.obj"),
            "Path spelling comparison must preserve distinct locators without lexical or filesystem resolution.");
    PathLess const                 less;
    std::set<Path, PathLess> const paths{native, generic, moved};
    require(!less(native, generic) && !less(generic, native) && paths.size() == 2 && paths.contains(L"E:/MODELS/Chair.obj"),
            "Path ordering must use the same case/separator equivalence as equality.");
    std::array const edits{
        FileEdit{.previous = {}, .destination = LR"(E:\Content\Chair.tasset)", .contents = {}},
        FileEdit{.previous = {}, .destination = L"e:/content/CHAIR.TASSET", .contents = {}},
    };
    bool rejected = false;
    try {
        check_edits(edits);
    } catch (std::invalid_argument const&) {
        rejected = true;
    }
    require(rejected, "A transaction must reject duplicate destinations written with different Windows path spellings.");
}

void tracked_locator_workflow(Path const& directory, Path const& fixture) {
    auto const root = directory / "source-locators";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    auto const original = root / "Original";
    std::filesystem::copy(fixture, original, std::filesystem::copy_options::recursive);
    auto const project_file = root / "Project/Locators.tproject";
    create_native_project(project_file, "Source locators");
    NativeProject project(project_file);
    auto          revisions = project_asset_revisions(project);
    auto          database = project.asset_store().load_catalog();
    auto const    baseline = database;
    auto const    source = original / "Workshop.obj";
    auto const    imported = assets::apply_native_import(database, assets::read_native_import(source, assets::AssetKind::Scene),
                                                         {.project_root = project_file.parent_path()});
    auto const    composition = imported.asset;
    auto const    group = database.find(composition)->import_provenance->group;
    write_project_changes(project, baseline, database, revisions);

    NativeProject reopened(project_file);
    database = reopened.asset_store().load_catalog();
    auto const saved = database;
    auto const saved_source = database.find(composition)->source;
    auto const original_source = database.find(composition)->import_provenance->original_source;
    require(!assets::native_import_uses_project_source(database, saved_source, {.existing = composition}) &&
                database.find(composition)->import_provenance->mode == assets::ImportSourceMode::TrackOriginal,
            "The tracked group must normally refresh from its upstream document.");
    require(saved_source.native().contains(L'/') && original_source.native().contains(L'/'),
            "The regression must reopen external source locators using the generic separators serialized in native assets.");
    auto spelling = saved_source.native();
    for (auto& character : spelling) {
        if (character == L'/') {
            character = L'\\';
        } else if (character >= L'a' && character <= L'z') {
            character = static_cast<wchar_t>(character - L'a' + L'A');
        }
    }
    Path const canonical_spelling = std::filesystem::weakly_canonical(Path(spelling));
    require(canonical_spelling.native().contains(L'\\'), "The reimport request must use native Windows separators.");
    auto const same_identities = [&](assets::AssetDatabase const& current) {
        return current.records().size() == saved.records().size() && std::ranges::all_of(saved.records(), [&](auto const& record) {
                   auto const* match = current.find(record.id);
                   return match && match->source_key == record.source_key &&
                          match->import_provenance.has_value() == record.import_provenance.has_value() &&
                          (!record.import_provenance || match->import_provenance->group == record.import_provenance->group);
               });
    };
    auto const reimported = assets::apply_native_import(database, assets::read_native_import(canonical_spelling, assets::AssetKind::Scene),
                                                        {.project_root = project_file.parent_path(), .existing = composition});
    require(reimported.asset == composition && !reimported.replace_hierarchy && same_identities(database),
            "Save/reopen then Reimport with equivalent Windows separators and case must retain every native identity and import group.");

    auto       dropped = saved;
    auto const repeated = assets::apply_native_import(dropped, assets::read_native_import(canonical_spelling, assets::AssetKind::Scene),
                                                      {.project_root = project_file.parent_path()});
    require(repeated.asset == composition && same_identities(dropped),
            "Repeated path import after reopening must find the existing source group without a selected asset.");

    auto const offline = root / "Offline";
    std::filesystem::rename(original, offline);
    bool unavailable = false;
    try {
        static_cast<void>(assets::read_project_import(saved, saved_source, assets::AssetKind::Scene, {.existing = composition}));
    } catch (std::exception const&) {
        unavailable = true;
    }
    require(unavailable, "Track Original must report an offline upstream instead of silently replaying old files.");
    auto const replay =
        assets::read_project_import(saved, saved_source, assets::AssetKind::Scene, {.existing = composition, .replay_snapshot = true});
    require(replay.fingerprint == saved.find(composition)->import_provenance->fingerprint,
            "Explicit snapshot replay must recover the saved OBJ dependency closure for a tracked original.");
    std::filesystem::rename(offline, original);

    auto const relocated = root / "Relocated";
    std::filesystem::copy(fixture, relocated, std::filesystem::copy_options::recursive);
    auto const before_relocation = database;
    bool       rejected = false;
    try {
        assets::apply_native_import(database, assets::read_native_import(relocated / "Workshop.obj", assets::AssetKind::Scene),
                                    {.project_root = project_file.parent_path(), .existing = composition});
    } catch (std::invalid_argument const& error) {
        rejected = std::string_view(error.what()).contains("Use Relink source");
    }
    require(rejected && same_database(database, before_relocation),
            "A genuinely relocated source must still require Relink and leave the catalog unchanged when rejected.");
    auto const relinked =
        assets::apply_native_import(database, assets::read_native_import(relocated / "Workshop.obj", assets::AssetKind::Scene),
                                    {.project_root = project_file.parent_path(), .existing = composition, .relink = true});
    require(relinked.asset == composition && same_identities(database) && database.find(composition)->import_provenance->group == group &&
                project::native_files::same_path(database.find(composition)->source, relocated / "Workshop.obj"),
            "An explicit source relink must accept the new locator while preserving native identities.");
}

void check_render(SceneDocument const& level, assets::AssetDatabase const& database, float panel_width) {
    auto const rendered = extract_render_world(level, database);
    require(rendered.sections.size() == 3, "The placed OBJ Composition must publish all three render sections.");
    auto const painted =
        std::ranges::find_if(rendered.sections, [](auto const& section) { return section.mesh->source_mesh_name == "Panel"; });
    require(painted != rendered.sections.end() && painted->mesh->max.x == panel_width && painted->material.roughness == 0.22F &&
                painted->material.opacity == 0.6F && painted->material.alpha_blend && painted->material.transmission == 0 &&
                painted->material.base_color_texture.image && painted->material.normal_texture.image,
            "Render extraction must resolve edited native materials, generated maps, and refreshed geometry without source files.");
    auto const pixels = platform::decode_texture_image(painted->material.base_color_texture.image->encoded);
    require(pixels.width == 2 && pixels.height == 2 && pixels.pixels[7] == 128,
            "Native texture bulk must preserve the imported packed opacity channel after reopening.");
}

void project_workflow(Path const& directory, Path const& fixture) {
    auto const root = directory / "obj-project";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    auto const original = root / "Original";
    std::filesystem::copy(fixture, original, std::filesystem::copy_options::recursive);
    auto const project_file = root / "Project/Workshop.tproject";
    create_native_project(project_file, "OBJ workflow");
    NativeProject project(project_file);
    auto          revisions = project_asset_revisions(project);
    auto          database = project.asset_store().load_catalog();
    auto const    baseline = database;
    auto const    source = original / "Workshop.obj";
    require(assets::is_model_source(source) && assets::is_model_source("WORKSHOP.OBJ") && assets::is_model_source("model.glb") &&
                !assets::is_model_source("material.mtl"),
            "Generic model dispatch must recognize OBJ case-insensitively without treating MTL sidecars as models.");
    auto const folder = project.asset_store().asset_folder(project_file.parent_path() / "Content/Models");
    auto const imported = assets::apply_native_import(
        database, assets::read_native_import(source, assets::AssetKind::Scene, true),
        {.project_root = project_file.parent_path(), .mode = assets::ImportSourceMode::ProjectSource, .destination_folder = folder});
    auto const  composition = imported.asset;
    auto const& record = *database.find(composition);
    auto const  upstream = record.source;
    auto const  group = record.import_provenance->group;
    auto const  material_id = database.find(upstream, "material:name:Painted")->id;
    auto const  mesh_id = database.find(upstream, "mesh:name:Panel")->id;
    auto const  corner_id = database.find(upstream, "mesh:name:Corner")->id;
    auto const  original_corner = *database.find(corner_id)->get<assets::StaticMeshAsset>();
    auto const  composition_graph = encode_native_graph(record.get<assets::SceneAsset>()->graph);
    require(record.import_provenance->importer == "obj" && record.import_provenance->fingerprint.size() == 64 && group &&
                upstream == source && database.find(material_id)->import_provenance->snapshot.files.empty() &&
                !imported.diagnostics.empty(),
            "Project-owned OBJ import must retain its importer identity, complete material/image closure, and conversion diagnostics.");
    auto const& files = record.import_provenance->snapshot.files;
    require(files.size() == 6, "An OBJ snapshot must contain exactly the document, MTL and four distinct image dependencies.");
    for (auto const* name : {"Workshop.obj", "Materials/Workshop.mtl", "Textures/Height.tga", "Textures/Colors.tga", "Textures/Opacity.tga",
                             "Textures/RoughMetal.tga"}) {
        require(std::ranges::any_of(files,
                                    [&](auto const& file) {
                                        return file.path == name && file.size == std::filesystem::file_size(original / name) &&
                                               file.fingerprint.size() == 64;
                                    }),
                "Missing or incomplete OBJ snapshot member.");
    }
    auto       material = *database.find(material_id)->get<assets::MaterialAsset>();
    auto const texture_id = material.textures[0].texture;
    require(texture_id && material.surface.alpha_blend && material.surface.opacity == 0.8F,
            "Native OBJ materials must replace image pointers with native texture asset IDs and preserve blend mode.");
    material.surface.base_color = {0.2F, 0.3F, 0.4F};
    material.surface.roughness = 0.22F;
    material.surface.opacity = 0.6F;
    database.replace(material_id, std::move(material));
    SceneDocument level;
    auto const    placement = place_scene_instance(level, database, composition, {3, 1, 0});
    require(level.size() == 1 && level.get<LinkedSceneInstance>(placement).source == composition,
            "A native imported OBJ must place as one linked Composition root in the ECS document.");
    auto const containing_scene = database.create("Workshop placement", assets::SceneAsset{.graph = std::move(level)}, "Scenes");
    write_project_changes(project, baseline, database, revisions);
    auto const level_path = project.asset_store().find(containing_scene)->path;
    auto const source_path = project.asset_store().find(composition)->path;
    std::filesystem::rename(original, root / "Original offline");

    NativeProject reopened(project_file);
    database = reopened.asset_store().load_catalog();
    auto opened = open_scene(level_path);
    check_render(opened.document, opened.assets, 2);
    auto const imported_scene = open_scene(source_path);
    require(source_path == project_file.parent_path() / "Content/Models/Workshop/Workshop.tscene" &&
                reopened.read_scene(source_path).id == composition && encode_native_graph(imported_scene.document) == composition_graph,
            "A project-owned model import must reopen directly as a Scene with its original authored entity IDs.");
    require(database.find(material_id)->get<assets::MaterialAsset>()->textures[0].texture == texture_id &&
                database.find(composition)->import_provenance->group == group &&
                std::ranges::all_of(database.records(),
                                    [&](auto const& member) {
                                        return !member.import_provenance || member.import_provenance->group != group ||
                                               member.folder == folder / "Workshop" /
                                                                    (member.kind() == assets::AssetKind::StaticMesh ? "Meshes"
                                                                     : member.kind() == assets::AssetKind::Material ? "Materials"
                                                                                                                    : "Textures") ||
                                               (member.id == composition && member.folder == folder / "Workshop");
                                    }),
            "Reopening must retain every native ID, group provenance, and requested content folder.");
    auto repeat = assets::apply_native_import(
        database, assets::read_project_import(database, upstream, assets::AssetKind::Scene, {.existing = composition}),
        {.project_root = project_file.parent_path(), .existing = composition});
    require(repeat.asset == composition && !repeat.replace_hierarchy &&
                encode_native_graph(database.find(composition)->get<assets::SceneAsset>()->graph) == composition_graph,
            "Reimport from the owned source closure must preserve unchanged ECS hierarchy identities.");

    auto const replacement = root / "Replacement";
    std::filesystem::copy(root / "Original offline", replacement, std::filesystem::copy_options::recursive);
    auto changed = test::read_text_fixture(replacement / "Workshop.obj");
    replace(changed, "v 2 0 0", "v 3 0 0");
    replace(changed, "v 2 2 0", "v 3 2 0");
    replace(changed, "usemtl Brushed\nf 6/1 7/2 8/3\nusemtl Painted\nf 6/4 9/5 7/6",
            "usemtl Painted\nf 6/4 9/5 7/6\nusemtl Brushed\nf 6/1 7/2 8/3");
    write(replacement / "Workshop.obj", changed);
    auto const before_refresh = database;
    auto       refreshed =
        assets::apply_native_import(database, assets::read_native_import(replacement / "Workshop.obj", assets::AssetKind::Scene, true),
                                    {.project_root = project_file.parent_path(), .existing = composition, .relink = true});
    require(refreshed.asset == composition && !refreshed.replace_hierarchy &&
                database.find(database.find(composition)->source, "mesh:name:Panel")->id == mesh_id &&
                database.find(database.find(composition)->source, "material:name:Painted")->id == material_id &&
                database.find(material_id)->get<assets::MaterialAsset>()->surface.roughness == 0.22F,
            "OBJ source relink must refresh geometry while preserving native IDs, hierarchy, and authored material values.");
    auto const& corner = *database.find(corner_id)->get<assets::StaticMeshAsset>();
    require(corner.slots.size() == original_corner.slots.size() &&
                std::ranges::equal(corner.slots, original_corner.slots,
                                   [](auto const& a, auto const& b) {
                                       return a.id == b.id && a.source_key == b.source_key && a.material == b.material;
                                   }) &&
                corner.slots[corner.primitives[0].slot].source_key == "name:Painted" &&
                corner.slots[corner.primitives[1].slot].source_key == "name:Brushed",
            "Reordered OBJ usemtl sections must follow named material identities without retargeting native slot edits.");
    check_render(opened.document, database, 3);
    auto const current_revisions = project_asset_revisions(reopened);
    revisions = current_revisions;
    write_project_changes(reopened, before_refresh, database, revisions);
    std::filesystem::rename(replacement, root / "Replacement offline");
    auto const saved_opened = open_scene(level_path);
    check_render(saved_opened.document, saved_opened.assets, 3);

    auto const before_failure = database;
    write(root / "broken.obj", "mtllib absent.mtl\nv 0 0 0\n");
    bool failed = false;
    try {
        assets::apply_native_import(database, assets::read_native_import(root / "broken.obj", assets::AssetKind::Scene), {});
    } catch (std::exception const&) {
        failed = true;
    }
    require(failed && same_database(database, before_failure), "A failed OBJ source read must leave the native catalog unchanged.");

    auto const drift = root / "Drift";
    std::filesystem::copy(root / "Replacement offline", drift, std::filesystem::copy_options::recursive);
    write(drift / "Workshop.obj", test::read_text_fixture(drift / "Workshop.obj") + "\n# fresh project snapshot\n");
    auto pending = assets::read_native_import(drift / "Workshop.obj", assets::AssetKind::Scene, true);
    write(drift / "Materials/Workshop.mtl",
          test::read_text_fixture(drift / "Materials/Workshop.mtl") + "\n# changed after source preparation\n");
    failed = false;
    try {
        assets::apply_native_import(database, std::move(pending),
                                    {.project_root = project_file.parent_path(), .existing = composition, .relink = true});
    } catch (std::exception const& error) {
        failed = std::string_view(error.what()).find("changed") != std::string_view::npos;
    }
    require(failed && same_database(database, before_failure),
            "A source dependency changing during snapshot capture must reject the entire staged native asset transaction.");

    auto other_format = assets::read_native_import(drift / "Workshop.obj", assets::AssetKind::Scene, true);
    std::get<assets::ModelSource>(other_format.payload).format = assets::ModelFormat::Gltf;
    failed = false;
    try {
        assets::apply_native_import(database, std::move(other_format),
                                    {.project_root = project_file.parent_path(), .existing = composition, .relink = true});
    } catch (std::invalid_argument const& error) {
        failed = std::string_view(error.what()).find("source format") != std::string_view::npos;
    }
    require(failed && same_database(database, before_failure),
            "Relinking must not combine incompatible OBJ and glTF source-identity namespaces.");
}
} // namespace

TEST(AssetsObjProject, Contracts) {
    tajs::test::TestDirectory temp;
    windows_path_spellings();
    tracked_locator_workflow(std::filesystem::absolute(temp.path()).lexically_normal(),
                             std::filesystem::absolute(tajs::test::fixtures() / "obj").lexically_normal());
    project_workflow(std::filesystem::absolute(temp.path()).lexically_normal(),
                     std::filesystem::absolute(tajs::test::fixtures() / "obj").lexically_normal());
}
