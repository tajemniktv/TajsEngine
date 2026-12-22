#include "tests/support/environment.h"
#include "tests/support/fixture_text.h"
#include "engine/assets/native_import.h"
#include "engine/entity_graph/native_graph.h"
#include "engine/platform/image.h"
#include "engine/project/project_authoring.h"
#include "engine/scene/scene_instances.h"
#include "engine/scene/animation.h"
#include "engine/scene/render_world.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace tajs;
using namespace tajs::scene;
using Path = std::filesystem::path;

using tajs::test::require;

void write(Path const& path, std::string_view text) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(text.data(), static_cast<std::streamsize>(text.size()));
    output.close();
    require(static_cast<bool>(output), "Could not write an FBX project test source.");
}

void replace(std::string& text, std::string_view from, std::string_view to) {
    auto const offset = text.find(from);
    require(offset != std::string::npos, "An FBX project fixture replacement target is missing.");
    text.replace(offset, from.size(), to);
}

bool same_database(assets::AssetDatabase const& a, assets::AssetDatabase const& b) {
    return a.records().size() == b.records().size() && std::ranges::all_of(a.records(), [&](auto const& record) {
               auto const* match = b.find(record.id);
               return match && same_authored_asset(record, *match);
           });
}

assets::MaterialSlot const& slot(assets::StaticMeshAsset const& mesh, std::string_view source_key) {
    auto const found = std::ranges::find(mesh.slots, source_key, &assets::MaterialSlot::source_key);
    require(found != mesh.slots.end(), "An expected native material slot is absent.");
    return *found;
}

void check_render(SceneDocument const& level, assets::AssetDatabase const& database, float width) {
    auto const rendered = extract_render_world(level, database);
    require(rendered.sections.size() == 8, "Two placed FBX assemblies must render both instances and both material sections.");
    unsigned shared = 0, overridden = 0, clay = 0;
    for (auto const& section : rendered.sections) {
        require(section.mesh->max.x == width && section.mesh->source_mesh_name == "Panel",
                "Each native FBX placement must use refreshed geometry from its shared mesh.");
        if (section.material.specular_factor == 0) {
            ++clay;
            require(!section.material.alpha_blend && !section.material.base_color_texture.image,
                    "Reimport must not retarget the independent Clay slot to the Painted material.");
        } else if (section.material.roughness == 0.82F) {
            ++overridden;
            require(!section.material.base_color_texture.image && section.material.opacity == 0.6F && section.material.alpha_blend,
                    "Per-instance material values and explicit texture clears must survive source refresh and save/reopen.");
        } else {
            ++shared;
            require(section.material.roughness == 0.22F && section.material.opacity == 0.6F && section.material.base_color_texture.image &&
                        section.material.transmission == 0,
                    "Shared native material edits must update every inheriting placement without affecting local overrides.");
            auto const pixels = platform::decode_texture_image(section.material.base_color_texture.image->encoded);
            require(pixels.width == 2 && pixels.height == 2 && pixels.pixels[0] == 255,
                    "Native bulk data must render the imported source texture with the external files offline.");
        }
    }
    require(shared == 2 && overridden == 2 && clay == 4,
            "Material overrides must remain confined to the selected linked assembly and stable source slot.");
}

void workflow(Path const& directory, Path const& fixtures) {
    auto const root = directory / "fbx-project";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    auto const original = root / "Original";
    std::filesystem::copy(fixtures, original, std::filesystem::copy_options::recursive);
    auto const project_file = root / "Project/Workshop.tproject";
    create_native_project(project_file, "FBX authoring");
    NativeProject project(project_file);
    auto          revisions = project_asset_revisions(project);
    auto          database = project.asset_store().load_catalog();
    auto const    baseline = database;
    auto const    source = original / "Workshop.fbx";
    require(assets::is_model_source(source) && assets::is_model_source("MODEL.FBX"),
            "Generic model dispatch must recognize FBX case-insensitively.");
    auto const imported =
        assets::apply_native_import(database, assets::read_native_import(source, assets::AssetKind::Scene, true),
                                    {.project_root = project_file.parent_path(), .mode = assets::ImportSourceMode::ProjectSource});
    auto const composition = imported.asset;
    auto const upstream = database.find(composition)->source;
    auto const group = database.find(composition)->import_provenance->group;
    auto const material_id = database.find(upstream, "material:name:Painted")->id;
    auto const mesh_id = database.find(upstream, "mesh:name:Panel")->id;
    auto const original_graph = encode_native_graph(database.find(composition)->get<assets::SceneAsset>()->graph);
    auto const painted_slot = slot(*database.find(mesh_id)->get<assets::StaticMeshAsset>(), "name:Painted").id;
    auto const clay_slot = slot(*database.find(mesh_id)->get<assets::StaticMeshAsset>(), "name:Clay").id;
    require(database.find(composition)->import_provenance->importer == "fbx" && group && !imported.diagnostics.empty() &&
                upstream == source && database.find(composition)->import_provenance->snapshot.files.size() == 2 &&
                std::ranges::any_of(database.find(composition)->import_provenance->snapshot.files,
                                    [&](auto const& file) {
                                        return file.path == "Textures/Colors.tga" &&
                                               file.size == std::filesystem::file_size(original / file.path) &&
                                               file.fingerprint.size() == 64;
                                    }) &&
                database.find(mesh_id)->import_provenance->snapshot.files.empty(),
            "Project-owned FBX must retain importer identity, dependencies, and animation/material conversion diagnostics.");
    auto       shared = *database.find(material_id)->get<assets::MaterialAsset>();
    auto const texture_id = shared.textures[0].texture;
    shared.surface.roughness = 0.22F;
    shared.surface.opacity = 0.6F;
    database.replace(material_id, shared);

    assets::MaterialInstanceAsset local{.parent = material_id};
    local.overrides.surface.roughness = 0.82F;
    local.overridden.set(static_cast<std::size_t>(assets::MaterialProperty::Roughness));
    auto const local_id = database.create("Painted local", local);
    require(database.resolve_material(local_id).base_color_texture.image == database.resolve_material(material_id).base_color_texture.image,
            "A new material instance must inherit source texture bindings by default.");
    auto const replacement_image = std::make_shared<assets::ImageAsset const>(
        assets::ImageAsset{platform::encode_texture_png(platform::RgbaImage{1, 1, {40, 100, 200, 255}})});
    auto const replacement_texture = database.create("Local color", assets::Texture2DAsset{.image = replacement_image, .extent = {1, 1}});
    local.overridden.set(static_cast<std::size_t>(assets::MaterialProperty::BaseColorTexture));
    local.overrides.textures[0].texture = replacement_texture;
    database.replace(local_id, local);
    require(database.resolve_material(local_id).base_color_texture.image == replacement_image,
            "A material instance texture replacement must resolve its selected native image.");
    local.overrides.textures[0] = {};
    database.replace(local_id, local);
    require(!database.resolve_material(local_id).base_color_texture.image,
            "An enabled empty texture override means Clear, independently of the parent binding.");
    local.overridden.reset(static_cast<std::size_t>(assets::MaterialProperty::BaseColorTexture));
    database.replace(local_id, local);
    require(database.resolve_material(local_id).base_color_texture.image == database.resolve_material(material_id).base_color_texture.image,
            "Disabling a texture override must restore inheritance rather than preserve an old clear.");
    local.overridden.set(static_cast<std::size_t>(assets::MaterialProperty::BaseColorTexture));
    database.replace(local_id, local);

    SceneDocument level;
    place_scene_instance(level, database, composition, {-2, 0, 0});
    auto const second = place_scene_instance(level, database, composition, {2, 0, 0});
    auto const resolved = resolve_scene_instances(level, database);
    auto       edited = resolved.graph;
    unsigned   assigned = 0;
    for (auto const& origin : resolved.origins) {
        if (origin.instance == second && edited.try_get<StaticMeshComponent>(origin.entity)) {
            set_material_slot(edited, origin.entity, painted_slot, local_id);
            ++assigned;
        }
    }
    require(assigned == 2 && store_scene_edits(level, resolved, edited),
            "A linked FBX placement must store sparse native material-slot overrides for both source mesh instances.");
    check_render(level, database, 1);
    auto const containing_scene = database.create("Workshop placement", assets::SceneAsset{.graph = std::move(level)}, "Scenes");
    write_project_changes(project, baseline, database, revisions);
    auto const level_path = project.asset_store().find(containing_scene)->path;
    std::filesystem::rename(original, root / "Original offline");

    NativeProject reopened(project_file);
    database = reopened.asset_store().load_catalog();
    auto const saved_baseline = database;
    auto const opened = open_scene(level_path);
    check_render(opened.document, opened.assets, 1);
    require(database.find(material_id)->get<assets::MaterialAsset>()->textures[0].texture == texture_id &&
                database.find(local_id)->get<assets::MaterialInstanceAsset>()->overridden.test(
                    static_cast<std::size_t>(assets::MaterialProperty::BaseColorTexture)),
            "Native material IDs and explicit clear intent must survive project reopening.");
    auto repeat = assets::apply_native_import(
        database,
        assets::read_project_import(database, upstream, assets::AssetKind::Scene, {.existing = composition, .replay_snapshot = true}),
        {.project_root = project_file.parent_path(), .existing = composition});
    require(repeat.asset == composition && !repeat.replace_hierarchy &&
                encode_native_graph(database.find(composition)->get<assets::SceneAsset>()->graph) == original_graph,
            "Reimporting an owned FBX snapshot must preserve the linked hierarchy and entity identities.");
    database.rename(mesh_id, "Authored panel");
    require(database.find(mesh_id)->source == upstream, "Renaming a native mesh must not silently change or relink its source locator.");

    auto const replacement = root / "Replacement";
    std::filesystem::copy(root / "Original offline", replacement, std::filesystem::copy_options::recursive);
    auto changed = test::read_text_fixture(replacement / "Workshop.fbx");
    replace(changed, "0,0,0,100,0,0,100,100,0,0,100,0", "0,0,0,150,0,0,150,100,0,0,100,0");
    replace(changed, "a: 0,1,-3,0,2,-4", "a: 0,2,-4,0,1,-3");
    replace(changed, "a: 0,1,2,0,2,3", "a: 0,2,3,0,1,2");
    replace(changed, "                a: 0,1\n", "                a: 1,0\n");
    write(replacement / "Workshop.fbx", changed);
    auto refreshed =
        assets::apply_native_import(database, assets::read_native_import(replacement / "Workshop.fbx", assets::AssetKind::Scene, true),
                                    {.project_root = project_file.parent_path(), .existing = composition, .relink = true});
    auto const& mesh = *database.find(mesh_id)->get<assets::StaticMeshAsset>();
    require(
        refreshed.asset == composition && !refreshed.replace_hierarchy && database.find(mesh_id)->name == "Authored panel" &&
            database.find(database.find(composition)->source, "mesh:name:Panel")->id == mesh_id &&
            slot(mesh, "name:Painted").id == painted_slot && slot(mesh, "name:Clay").id == clay_slot &&
            mesh.slots[mesh.primitives[0].slot].source_key == "name:Clay" &&
            mesh.slots[mesh.primitives[1].slot].source_key == "name:Painted" &&
            database.find(database.find(composition)->source, "material:name:Painted")->id == material_id,
        "Source relink and section reorder must follow durable material identities, preserve native renames, and refresh shared geometry.");
    check_render(opened.document, database, 1.5F);
    revisions = project_asset_revisions(reopened);
    write_project_changes(reopened, saved_baseline, database, revisions);
    std::filesystem::rename(replacement, root / "Replacement offline");
    auto const final = open_scene(level_path);
    check_render(final.document, final.assets, 1.5F);

    auto const before_failure = database;
    auto const drift = root / "Drift";
    std::filesystem::copy(root / "Replacement offline", drift, std::filesystem::copy_options::recursive);
    write(drift / "Workshop.fbx", test::read_text_fixture(drift / "Workshop.fbx") + "\n; fresh project snapshot\n");
    auto pending = assets::read_native_import(drift / "Workshop.fbx", assets::AssetKind::Scene, true);
    write(drift / "Textures/Colors.tga", "changed after source preparation");
    bool failed = false;
    try {
        assets::apply_native_import(database, std::move(pending),
                                    {.project_root = project_file.parent_path(), .existing = composition, .relink = true});
    } catch (std::exception const& error) {
        failed = std::string_view(error.what()).find("changed") != std::string_view::npos;
    }
    require(failed && same_database(database, before_failure),
            "Changing a dependency during FBX snapshot capture must reject the entire staged native asset transaction.");
}

void recovery_workflow(Path const& directory, Path const& fixtures) {
    auto const root = directory / "fbx-recovery-project";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    auto const source_directory = root / "Original";
    std::filesystem::copy(fixtures, source_directory, std::filesystem::copy_options::recursive);
    auto const source = source_directory / "Workshop.fbx";
    auto const strict_complete = assets::read_native_import(source, assets::AssetKind::Scene, true);
    auto const recovery_complete = assets::read_native_import(source, assets::AssetKind::Scene, true, {.allow_missing_textures = true});
    require(strict_complete.fingerprint != recovery_complete.fingerprint,
            "The selected recovery policy must participate in a project source snapshot's fingerprint.");
    std::filesystem::remove(source_directory / "Textures/Colors.tga");
    auto const project_file = root / "Project/Recovery.tproject";
    create_native_project(project_file, "Explicit image recovery");
    NativeProject project(project_file);
    auto          database = project.asset_store().load_catalog();
    auto const    baseline = database;
    bool          failed = false;
    try {
        static_cast<void>(
            assets::apply_native_import(database, assets::read_native_import(source, assets::AssetKind::Scene, true),
                                        {.project_root = project_file.parent_path(), .mode = assets::ImportSourceMode::ProjectSource}));
    } catch (assets::MissingTextureDependency const&) {
        failed = true;
    }
    require(failed && same_database(database, baseline), "Default strict FBX failure must leave the native catalog unchanged.");
    assets::NativeImportOptions options{
        .project_root = project_file.parent_path(), .mode = assets::ImportSourceMode::ProjectSource, .allow_missing_textures = true};
    auto const prepared =
        assets::read_native_import(source, assets::AssetKind::Scene, true, assets::native_import_model_options(database, source, options));
    require(prepared.files.size() == 1, "The recovered snapshot must contain only readable source dependencies.");
    auto const imported = assets::apply_native_import(database, prepared, options);
    auto const composition = imported.asset;
    require(database.find(composition)->import_provenance->allow_missing_textures && !imported.diagnostics.empty(),
            "Explicit recovery must publish its policy and visible missing-image diagnostics with the import group.");
    SceneDocument level;
    place_scene_instance(level, database, composition);
    auto       revisions = project_asset_revisions(project);
    auto const containing_scene = database.create("Recovered", assets::SceneAsset{.graph = std::move(level)}, "Scenes");
    write_project_changes(project, baseline, database, revisions);
    auto const level_path = project.asset_store().find(containing_scene)->path;
    std::filesystem::rename(source_directory, root / "Original offline");
    NativeProject reopened(project_file);
    database = reopened.asset_store().load_catalog();
    auto const  upstream = database.find(composition)->source;
    auto const& files = database.find(composition)->import_provenance->snapshot.files;
    require(files.size() == 1 && files.front().path == "Workshop.fbx",
            "Recovered FBX must pack just the document, never a placeholder for an omitted dependency.");
    auto const reopened_level = open_scene(level_path);
    auto const rendered = extract_render_world(reopened_level.document, reopened_level.assets);
    require(rendered.sections.size() == 4 &&
                std::ranges::all_of(rendered.sections, [](auto const& section) { return !section.material.base_color_texture.image; }) &&
                std::ranges::all_of(
                    database.records(),
                    [](auto const& record) { return !record.import_provenance || record.import_provenance->allow_missing_textures; }),
            "Recovered geometry/materials and the persisted import policy must reopen with every original source offline.");
    options = {.project_root = project_file.parent_path(), .existing = composition, .replay_snapshot = true};
    auto const inherited_policy = assets::native_import_model_options(database, upstream, options);
    require(inherited_policy.allow_missing_textures, "Reimport must inherit the persisted recovery policy without another opt-in.");
    auto const repeat =
        assets::apply_native_import(database, assets::read_project_import(database, upstream, assets::AssetKind::Scene, options), options);
    require(repeat.asset == composition && !repeat.replace_hierarchy &&
                database.find(composition)->import_provenance->allow_missing_textures,
            "Reimporting a recovered project snapshot must preserve hierarchy identities and its explicit policy.");
    auto const before = database;
    auto       prepared_again = assets::read_project_import(database, upstream, assets::AssetKind::Scene, options);
    options.allow_missing_textures = false;
    require(!assets::native_import_model_options(database, upstream, options).allow_missing_textures,
            "An explicit strict policy must override the inherited recovery choice.");
    failed = false;
    try {
        static_cast<void>(assets::apply_native_import(database, std::move(prepared_again), options));
    } catch (std::invalid_argument const& error) {
        failed = std::string_view(error.what()).find("recovery policy") != std::string_view::npos;
    }
    require(failed && same_database(database, before),
            "A policy mismatch between source preparation and publication must reject without changing native assets.");
}

void animation_workflow(Path const& directory, Path const& fixtures) {
    auto const root = directory / "fbx-animation-project";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root / "Original");
    std::filesystem::copy_file(fixtures / "Rig.fbx", root / "Original/Rig.fbx");
    auto const project_file = root / "Project/Rig.tproject";
    create_native_project(project_file, "FBX native animation");
    NativeProject project(project_file);
    auto          database = project.asset_store().load_catalog();
    auto const    baseline = database;
    auto const    imported =
        assets::apply_native_import(database, assets::read_native_import(root / "Original/Rig.fbx", assets::AssetKind::Scene, true),
                                    {.project_root = project_file.parent_path(), .mode = assets::ImportSourceMode::ProjectSource});
    auto const composition = imported.asset;
    auto const upstream = database.find(composition)->source;
    auto const graph = encode_native_graph(database.find(composition)->get<assets::SceneAsset>()->graph);
    auto const animation = std::ranges::find_if(
        database.records(), [](auto const& record) { return record.template get<assets::AnimationSetAsset>() != nullptr; });
    require(animation != database.records().end() && animation->get<assets::AnimationSetAsset>()->clips.size() == 2,
            "Project-owned FBX import must create a durable AnimationSet with every source clip.");
    auto const animation_id = animation->id;
    auto       evaluate = [](SceneDocument const& level, assets::AssetDatabase const& assets) {
        AnimationSystem system;
        auto const      initial = extract_render_world(level, assets, &system);
        require(initial.sections.size() == 1 && system.playback().size() == 1,
                "A placed FBX rig must bind one player and one deformed mesh.");
        require(system.advance(.5F), "Imported FBX clips must play through the native animation system.");
        auto const posed = extract_render_world(level, assets, &system);
        require(posed.sections[0].mesh != initial.sections[0].mesh && posed.sections[0].mesh->previous_pose_valid,
                "Playing an imported FBX clip must publish changed geometry with previous-pose motion.");
        std::vector<DirectX::XMFLOAT3> positions;
        for (auto const& vertex : posed.sections[0].mesh->vertices) {
            DirectX::XMFLOAT3 position;
            DirectX::XMStoreFloat3(&position, DirectX::XMVector3TransformCoord(DirectX::XMLoadFloat3(&vertex.position),
                                                                               DirectX::XMLoadFloat4x4(&posed.sections[0].transform)));
            positions.push_back(position);
        }
        return positions;
    };
    SceneDocument level;
    place_scene_instance(level, database, composition);
    auto const expected = evaluate(level, database);
    auto       revisions = project_asset_revisions(project);
    auto const containing_scene = database.create("Rig placement", assets::SceneAsset{.graph = std::move(level)}, "Scenes");
    write_project_changes(project, baseline, database, revisions);
    auto const level_path = project.asset_store().find(containing_scene)->path;
    std::filesystem::rename(root / "Original", root / "Original offline");
    auto const reopened = open_scene(level_path);
    auto const actual = evaluate(reopened.document, reopened.assets);
    require(actual.size() == expected.size() &&
                std::equal(actual.begin(), actual.end(), expected.begin(),
                           [](auto const& a, auto const& b) { return a.x == b.x && a.y == b.y && a.z == b.z; }),
            "FBX clips, skin weights, inverse binds and progressive morphs must play identically with source files offline.");
    database = NativeProject(project_file).asset_store().load_catalog();
    auto const repeat = assets::apply_native_import(
        database,
        assets::read_project_import(database, upstream, assets::AssetKind::Scene, {.existing = composition, .replay_snapshot = true}),
        {.project_root = project_file.parent_path(), .existing = composition});
    require(repeat.asset == composition && !repeat.replace_hierarchy && database.find(animation_id) &&
                encode_native_graph(database.find(composition)->get<assets::SceneAsset>()->graph) == graph,
            "Project-owned FBX rig reimport must preserve AnimationSet, player and node identities.");
}
} // namespace

TEST(AssetsFbxProject, Contracts) {
    tajs::test::TestDirectory temp;
    workflow(std::filesystem::absolute(temp.path()).lexically_normal(),
             std::filesystem::absolute(tajs::test::fixtures() / "fbx").lexically_normal());
    recovery_workflow(std::filesystem::absolute(temp.path()).lexically_normal(),
                      std::filesystem::absolute(tajs::test::fixtures() / "fbx").lexically_normal());
    animation_workflow(std::filesystem::absolute(temp.path()).lexically_normal(),
                       std::filesystem::absolute(tajs::test::fixtures() / "fbx").lexically_normal());
}
