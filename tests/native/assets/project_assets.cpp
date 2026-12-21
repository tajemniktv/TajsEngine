#include "tests/support/environment.h"
#include "engine/entity_graph/native_graph.h"
#include "engine/assets/native_import.h"
#include "engine/assets/native_asset_codec.h"
#include "engine/platform/mapped_file.h"
#include "engine/assets/canonical_mesh.h"
#include "engine/scene/authoring.h"
#include "engine/scene/scene_instances.h"
#include "engine/platform/png.h"
#include "engine/scene/render_world.h"
#include "engine/project/project_authoring.h"

#include "thirdparty/nlohmann/json.hpp"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

namespace {
using namespace tajs;
using namespace tajs::scene;

enum class Fixture { Original, Reordered };

using tajs::test::require;

void write_mesh(const std::filesystem::path& path, Fixture fixture) {
    std::ofstream  target(path, std::ios::binary | std::ios::trunc);
    constexpr auto beacon = R"({"name":"Beacon","primitives":[{"attributes":{"POSITION":0,"TEXCOORD_0":1,"TEXCOORD_1":1},"material":0}]})";
    constexpr auto bracket =
        R"({"name":"Bracket","primitives":[{"attributes":{"POSITION":0,"TEXCOORD_0":1,"TEXCOORD_1":1},"material":1}]})";
    target << R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0,1,2]}],"nodes":[)";
    if (fixture == Fixture::Original) {
        target << R"({"name":"Beacon one","mesh":0},{"name":"Bracket","mesh":1},{"name":"Beacon two","mesh":0}],"meshes":[)" << beacon
               << ',' << bracket;
    } else {
        target << R"({"name":"Beacon one","mesh":1},{"name":"Bracket","mesh":0},{"name":"Beacon two","mesh":1}],"meshes":[)" << bracket
               << ',' << beacon;
    }
    target << R"(],"materials":[{"pbrMetallicRoughness":{"roughnessFactor":)" << (fixture == Fixture::Original ? "0.8" : "0.4")
           << R"(,"baseColorTexture":{"index":0,"texCoord":1},"metallicFactor":)" << (fixture == Fixture::Original ? "0.25" : "0.9")
           << R"(},"extensions":{"KHR_materials_specular":{"specularFactor":)" << (fixture == Fixture::Original ? "1" : "0.6")
           << R"(}}},{"pbrMetallicRoughness":{"roughnessFactor":0.6}}],)"
           << R"("textures":[{"source":0,"sampler":0}],"images":[{"uri":"parent.png"}],"samplers":[{"wrapS":33071,"wrapT":33648}],)"
           << R"("buffers":[{"byteLength":60,"uri":"data:application/octet-stream;base64,)"
           << (fixture == Fixture::Original ? "AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAAAAAAAAAAAAAAAIA/AAAAAAAAAAAAAIA/"
                                            : "AAAAAAAAAAAAAAAAAAAAQAAAAAAAAAAAAAAAAAAAgD8AAAAAAAAAAAAAAAAAAIA/AAAAAAAAAAAAAIA/")
           << R"("}],"bufferViews":[{"buffer":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":24}],)"
           << R"("accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[2,1,0]},)"
           << R"({"bufferView":1,"componentType":5126,"count":3,"type":"VEC2"}]})";
    target.close();
    require(static_cast<bool>(target), "Could not write the glTF asset fixture.");
}

void check_slot_commands(assets::AssetDatabase database, assets::AssetId mesh_id) {
    auto       mesh = *database.find(mesh_id)->get<assets::StaticMeshAsset>();
    auto const slot = mesh.slots.front().identifier();
    auto const original_material = mesh.slots.front().material;
    auto const new_material = database.create("Replacement finish", assets::MaterialAsset{});
    mesh.slots.insert(mesh.slots.begin(), {.name = "Other slot", .material = original_material, .id = "other-slot", .source_key = {}});
    for (auto& primitive : mesh.primitives) {
        ++primitive.slot;
    }
    database.replace(mesh_id, std::move(mesh));

    AssetEdit change{.operation = AssetOperation::SetMeshSlotMaterial, .asset = mesh_id, .reference = new_material, .property = slot};
    require(apply_asset_edit(database, change).changed && !apply_asset_edit(database, change).changed,
            "The same mesh slot command must change the referenced slot exactly once after reordering.");
    auto const& changed = *database.find(mesh_id)->get<assets::StaticMeshAsset>();
    require(changed.slots.front().material == original_material && changed.slots.back().material == new_material,
            "Changing a mesh slot by ID leaves its reordered sibling alone.");
    SceneDocument level;
    auto const    entity = place_asset(level, database, mesh_id);
    auto assign = AssetEdit{.operation = AssetOperation::AssignMaterial, .asset = original_material, .property = slot, .entity = entity};
    apply_asset_edit(level, database, assign);
    auto const& overrides = level.get<StaticMeshComponent>(entity).materials;
    require(overrides.size() == 1 && overrides.front().slot == slot && overrides.front().material == original_material,
            "The entity override targets the same slot ID after reordering.");
    assign.property.clear();
    try {
        apply_asset_edit(level, database, assign);
    } catch (std::invalid_argument const&) {
        return;
    }
    throw std::runtime_error("An entity slot command without an ID must be rejected.");
}

void check_reimport_and_material_authoring(const std::filesystem::path& directory, const std::filesystem::path& source) {
    assets::AssetDatabase database;
    const auto            first = assets::import_gltf_assets(database, source, assets::load_gltf(source));
    require(first.size() == 2 && first[0] && first[1] && first[0] != first[1],
            "Named source meshes must import as independent native assets.");
    {
        assets::AssetDatabase custom;
        auto                  model = assets::load_gltf(source);
        auto                  ids = assets::import_model_assets(custom, source, model, false, assets::SharedCollision::Sphere);
        require(custom.find(ids.at(0))->get<assets::StaticMeshAsset>()->collision == assets::SharedCollision::Sphere,
                "Direct model imports must honor the caller's collision default.");
        assets::import_gltf_scene(custom, source, model, true, assets::SharedCollision::None);
        require(custom.find(ids.at(0))->get<assets::StaticMeshAsset>()->collision == assets::SharedCollision::Sphere,
                "A later scene import must preserve the existing mesh policy.");
    }
    const auto beacon = first[0];
    check_slot_commands(database, beacon);
    const auto original = *database.find(beacon)->get<assets::StaticMeshAsset>();
    require(original.collision == assets::SharedCollision::Bounds, "New mesh imports should default to box bounds.");
    const auto slot = original.slots.front().identifier();
    const auto parent = original.slots.front().material;
    const auto original_binding = database.resolve_authored_material(parent).textures.front();
    require(original_binding.texture && original_binding.texcoord == 1 && original_binding.address_u == assets::TextureAddress::Clamp &&
                original_binding.address_v == assets::TextureAddress::Mirror,
            "Import must preserve the authored UV channel and independent addressing axes.");

    const auto image = directory / "authored texture.png";
    platform::write_png(image, 1, 1, {48, 93, 211, 255});
    const auto replacement =
        assets::import_texture_asset(database, image, assets::read_texture_source(image, assets::AssetKind::Texture2D));
    const auto instance = database.create("Beacon paint", assets::MaterialInstanceAsset{.parent = parent});
    auto       binding = original_binding;
    binding.texture = replacement;
    database.set_material_texture(instance, "base_color_texture", binding);
    database.set_material_texture(instance, "emissive_texture", assets::AssetTextureBinding{replacement});
    database.set_material_texture(instance, "coat_normal_texture", assets::AssetTextureBinding{replacement});
    require(database.set_material_parameter(instance, "metallic", "0.25") &&
                !database.set_material_parameter(instance, "metallic", "0.25") &&
                database.set_material_parameter(instance, "specular", "1"),
            "Equal-value material instance overrides must be authored exactly once.");
    database.set_material_parameter(instance, "emission", "27, 3, 0");
    database.set_material_parameter(instance, "alpha_cutoff", "0.25");
    database.set_material_parameter(instance, "ior", "1.75");
    database.set_material_parameter(instance, "attenuation_distance_m", "25 cm");
    database.set_material_parameter(instance, "unlit", "true");

    const auto authored_default = database.create("Default Beacon finish", assets::MaterialInstanceAsset{.parent = parent});
    auto       authored = original;
    authored.slots.front().name = "Beacon housing";
    authored.slots.front().material = authored_default;
    authored.collision = assets::SharedCollision::MeshTriangles;
    authored.weld_vertices = true;
    authored.collision_padding_m = .125f;
    database.replace(beacon, std::move(authored));
    database.rename(beacon, "Authored Beacon");
    database.move(beacon, L"Custom/Meshes");

    SceneDocument level;
    const auto    override_placement = place_asset(level, database, beacon);
    static_cast<void>(place_asset(level, database, beacon));
    apply_asset_edit(level, database,
                     {.operation = AssetOperation::AssignMaterial, .asset = instance, .property = slot, .entity = override_placement});
    database.set_material_parameter(parent, "metallic", "0.75");
    write_mesh(source, Fixture::Reordered);
    const auto second = assets::import_gltf_assets(database, source, assets::load_gltf(source), true);
    require(second.size() == 2 && second[0] == first[1] && second[1] == beacon,
            "Reordered named meshes must retain stable native identities.");
    const auto& updated = *database.find(beacon)->get<assets::StaticMeshAsset>();
    require(updated.slots.front().identifier() == slot && updated.slots.front().name == "Beacon housing" &&
                updated.slots.front().material == authored_default &&
                updated.primitives.front().mesh->max.x > original.primitives.front().mesh->max.x,
            "Reimport must refresh geometry without replacing stable material slots or authored defaults.");
    require(updated.collision == assets::SharedCollision::MeshTriangles && updated.weld_vertices && updated.collision_padding_m == .125f &&
                database.find(beacon)->name == "Authored Beacon" && database.find(beacon)->folder == L"Custom/Meshes",
            "Reimport must retain authored geometry and collision settings, asset name, and asset folder.");

    const auto  world = extract_render_world(level, database);
    const auto& painted = world.sections.at(0);
    const auto& shared = world.sections.at(1);
    require(painted.mesh == shared.mesh && painted.material.metallic == 0.25f && shared.material.metallic == 0.75f,
            "Independent material assignments must preserve shared geometry and inherited authored values.");
    const auto& surface = painted.material;
    require(surface.base_color_texture.texcoord == original_binding.texcoord &&
                surface.base_color_texture.address_u == original_binding.address_u &&
                surface.base_color_texture.address_v == original_binding.address_v &&
                surface.base_color_texture.image == surface.emissive_texture.image &&
                surface.base_color_texture.image == surface.coat_normal_texture.image &&
                surface.base_color_texture.image != shared.material.base_color_texture.image && surface.emission.x == 27 &&
                surface.emission.y == 3 && surface.alpha_cutoff == 0.25f && surface.specular_factor == 1 &&
                surface.index_of_refraction == 1.75f && surface.attenuation_distance_m == 0.25f && surface.unlit,
            "Typed optical edits and shared texture payloads must survive renderer extraction.");

    database.set_material_texture(instance, "base_color_texture", assets::AssetTextureBinding{});
    require(!database.resolve_material(instance).base_color_texture.image,
            "An explicit empty texture assignment must suppress the inherited texture.");
    database.set_material_texture(instance, "base_color_texture", std::nullopt);
    database.set_material_parameter(instance, "metallic", std::nullopt);
    const auto reset = database.resolve_material(instance);
    require(reset.base_color_texture.image == shared.material.base_color_texture.image && reset.metallic == 0.75f,
            "Reset must restore the current native parent settings.");
}

void check_imported_hierarchy_identity(std::filesystem::path const& directory) {
    auto const source = directory / "linked-import.gltf";
    write_mesh(source, Fixture::Original);
    assets::AssetDatabase database;
    auto const            initial = assets::apply_native_import(database, assets::read_native_import(source, assets::AssetKind::Scene), {});
    auto const            composition = initial.asset;
    auto const            member = [](EntityWorld const& graph, std::string_view name) -> EntityRecord {
        auto const found = std::ranges::find_if(graph.entities(), [&](EntityId id) { return graph.get<NameComponent>(id).value == name; });
        if (found == graph.entities().end()) {
            throw std::runtime_error("Expected imported hierarchy member.");
        }
        return graph.record(*found);
    };
    auto const    initial_graph = database.find(composition)->get<assets::SceneAsset>()->graph;
    auto const    source_member = member(initial_graph, "Beacon one").id;
    auto const    mesh = member(initial_graph, "Beacon one").components.static_mesh->mesh;
    auto const    original_extent = database.find(mesh)->get<assets::StaticMeshAsset>()->primitives.front().mesh->max.x;
    SceneDocument level;
    auto const    instance = place_scene_instance(level, database, composition);
    auto          resolved = resolve_scene_instances(level, database);
    auto const    linked_member = member(resolved.graph, "Beacon one").id;
    auto          edited = resolved.graph;
    apply_property_edit(edited, {linked_member, "static_mesh.visible", "false"});
    store_scene_edits(level, resolved, edited);

    auto with_allocator_history = *database.find(composition)->get<assets::SceneAsset>();
    with_allocator_history.graph.next_entity_id += 40;
    auto const high_water = with_allocator_history.graph.next_entity_id;
    database.replace(composition, std::move(with_allocator_history));
    write_mesh(source, Fixture::Reordered);
    auto refreshed = assets::apply_native_import(database, assets::read_native_import(source, assets::AssetKind::Scene),
                                                 {.project_root = {}, .existing = composition});
    resolved = resolve_scene_instances(level, database);
    require(!refreshed.replace_hierarchy &&
                member(database.find(composition)->get<assets::SceneAsset>()->graph, "Beacon one").id == source_member &&
                database.find(composition)->get<assets::SceneAsset>()->graph.next_entity_id == high_water &&
                database.find(mesh)->get<assets::StaticMeshAsset>()->primitives.front().mesh->max.x > original_extent &&
                member(resolved.graph, "Beacon one").id == linked_member &&
                !member(resolved.graph, "Beacon one").components.static_mesh->visible,
            "Geometry reimport with an unchanged hierarchy preserves source IDs, allocator history, and instance overrides.");

    auto json = [&] {
        std::ifstream file(source, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(file), {});
    }();
    auto const order = json.find("\"nodes\":[0,1,2]");
    require(order != std::string::npos, "The hierarchy fixture needs its original source root order.");
    json.replace(order, std::string_view("\"nodes\":[0,1,2]").size(), "\"nodes\":[2,1,0]");
    std::ofstream(source, std::ios::binary | std::ios::trunc) << json;
    auto replacement = assets::apply_native_import(database, assets::read_native_import(source, assets::AssetKind::Scene),
                                                   {.project_root = {}, .existing = composition});
    require(
        replacement.replace_hierarchy &&
            member(database.find(composition)->get<assets::SceneAsset>()->graph, "Beacon one").id == source_member &&
            std::ranges::any_of(replacement.diagnostics,
                                [](auto const& message) { return message.find("old instance overrides dormant") != std::string::npos; }),
        "Reordered source nodes require an explicit hierarchy decision and preserve current identities before acceptance.");
    bool rejected = false;
    try {
        assets::import_gltf_scene(database, source, assets::load_gltf(source), true);
    } catch (std::invalid_argument const&) {
        rejected = true;
    }
    require(rejected && member(database.find(composition)->get<assets::SceneAsset>()->graph, "Beacon one").id == source_member,
            "The direct import API must not bypass the explicit hierarchy replacement decision.");
    assets::replace_imported_hierarchy(database, std::move(*replacement.replace_hierarchy));
    auto const replaced = database.find(composition)->get<assets::SceneAsset>()->graph;
    resolved = resolve_scene_instances(level, database);
    auto const replacement_member = member(resolved.graph, "Beacon one").id;
    require(std::ranges::all_of(replaced.entities(), [high_water](EntityId id) { return id >= high_water; }) &&
                replacement_member != linked_member && member(resolved.graph, "Beacon one").components.static_mesh->visible &&
                !level.get<LinkedSceneInstance>(instance).overrides.empty(),
            "Explicit hierarchy replacement allocates fresh IDs and cannot retarget an old local override to reordered source nodes.");
    refreshed = assets::apply_native_import(database, assets::read_native_import(source, assets::AssetKind::Scene),
                                            {.project_root = {}, .existing = composition});
    resolved = resolve_scene_instances(level, database);
    require(!refreshed.replace_hierarchy && member(resolved.graph, "Beacon one").id == replacement_member &&
                member(resolved.graph, "Beacon one").components.static_mesh->visible,
            "Repeating an unchanged import preserves replacement identities while old overrides remain dormant.");
}

void write_external_model(const std::filesystem::path& source, bool changed) {
    std::filesystem::create_directories(source.parent_path());
    const auto sidecars = source.parent_path().parent_path();
    write_mesh(source, changed ? Fixture::Reordered : Fixture::Original);
    auto json = [&] {
        std::ifstream file(source, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(file), {});
    }();
    constexpr std::string_view embedded = "data:application/octet-stream;base64,";
    const auto                 uri = json.find(embedded);
    json.replace(uri, json.find('"', uri) - uri, "../mesh.bin");
    json.replace(json.find("parent.png"), std::string_view("parent.png").size(), "../parent.png");
    if (changed)
        json.replace(json.find("\"name\":\"Bracket\",\"primitives\""), std::string_view("\"name\":\"Bracket\",\"primitives\"").size(),
                     "\"name\":\"Mount\",\"primitives\"");
    std::ofstream(source, std::ios::binary | std::ios::trunc) << json;
    const std::array<float, 15> geometry{0, 0, 0, changed ? 2.f : 1.f, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 1};
    std::ofstream(sidecars / "mesh.bin", std::ios::binary | std::ios::trunc)
        .write(reinterpret_cast<const char*>(geometry.data()), static_cast<std::streamsize>(sizeof(geometry)));
    if (changed)
        platform::write_png(sidecars / "parent.png", 2, 1, {50, 70, 220, 255, 120, 70, 210, 255});
    else
        platform::write_png(sidecars / "parent.png", 1, 1, {240, 240, 240, 255});
}

void check_project_source_and_relink(const std::filesystem::path& directory) {
    const auto fixture = directory / assets::asset_id_string(assets::new_asset_id());
    const auto project_path = fixture / "Project/Study.tproject";
    const auto original = fixture / "Original/Model/sample.gltf";
    const auto replacement = fixture / "Relinked/Model/sample.gltf";
    write_external_model(original, false);
    write_external_model(replacement, true);
    create_native_project(project_path, "Project-owned source test", {.content_roots = {L"Content", L"Shared"}});
    auto const header = tajs::project::ObjectReader(project_path).snapshot(true);
    auto       descriptor = nlohmann::json::parse(header.descriptor);
    require(descriptor.at("mesh_import_collision") == "bounds", "New projects must expose the default collision mode.");
    descriptor["mesh_import_collision"] = "sphere";
    tajs::project::CatalogWrite settings(project_path, false, header.generation);
    settings.descriptor(descriptor.dump(2));
    settings.commit();
    NativeProject project(project_path);
    require(project.descriptor().mesh_import_collision == assets::SharedCollision::Sphere, "Project collision defaults must load.");
    auto       revisions = project_asset_revisions(project);
    auto       database = project.asset_store().load_catalog();
    const auto baseline = database;
    const auto folder = project_path.parent_path() / "Shared/Models";
    const auto destination = project.asset_store().asset_folder(folder);
    database.create("Existing", assets::MaterialAsset{}, destination / "SAMPLE/Materials");
    const auto  initial = assets::apply_native_import(database, assets::read_native_import(original, assets::AssetKind::Scene, true),
                                                      {.project_root = project_path.parent_path(),
                                                       .mode = assets::ImportSourceMode::ProjectSource,
                                                       .destination_folder = destination,
                                                       .mesh_import_collision = project.descriptor().mesh_import_collision});
    const auto  composition = initial.asset;
    const auto& record = *database.find(composition);
    const auto  group = record.import_provenance->group;
    const auto  upstream = record.source;
    const auto  fingerprint = record.import_provenance->fingerprint;
    const auto  texture = database.find(upstream, "texture:index:0")->id;
    const auto  removed_mesh = database.find(upstream, "mesh:name:Bracket")->id;
    require(group && fingerprint.size() == 64 && record.import_provenance->importer == "gltf" &&
                record.import_provenance->importer_version == 3 && upstream == original &&
                record.import_provenance->mode == assets::ImportSourceMode::ProjectSource,
            "Project-source glTF must keep its upstream locator and group provenance.");
    auto check_snapshot = [&](std::filesystem::path const& location) {
        auto const& files = database.find(composition)->import_provenance->snapshot.files;
        require(files.size() == 3, "A glTF snapshot must have exactly the root and two sidecars.");
        for (auto const* name : {"sample.gltf", "../mesh.bin", "../parent.png"}) {
            platform::MappedFile const file(location.parent_path() / name);
            require(std::ranges::any_of(files,
                                        [&](auto const& entry) {
                                            return entry.path == name && entry.size == file.bytes().size() &&
                                                   entry.fingerprint == assets::hash_asset_bytes(file.bytes());
                                        }),
                    "Packed glTF member must preserve its document-relative path, size and content fingerprint.");
        }
    };
    check_snapshot(original);
    auto const group_folder = destination / "sample 2";
    require(record.name == "sample" && record.folder == group_folder && database.find(texture)->name == "parent",
            "Import folders must avoid case-insensitive collisions while preserving source names.");
    require(assets::native_import_uses_project_source(database, original, {}) &&
                assets::native_import_uses_project_source(
                    database, replacement, {.project_root = project_path.parent_path(), .existing = composition, .relink = true}),
            "Repeating a project-source import by original path or relinking by asset ID must read the full source closure.");
    write_project_changes(project, baseline, database, revisions);

    std::filesystem::rename(fixture / "Original", fixture / "Original offline");
    NativeProject reopened(project_path);
    database = reopened.asset_store().load_catalog();
    require(std::ranges::all_of(database.records(),
                                [&](auto const& member) {
                                    return !member.import_provenance || member.import_provenance->group != group ||
                                           reopened.asset_store().find(member.id)->path.parent_path() ==
                                               (member.id == composition
                                                    ? folder / "sample 2"
                                                    : folder / "sample 2" /
                                                          (member.kind() == assets::AssetKind::StaticMesh ? "Meshes"
                                                           : member.kind() == assets::AssetKind::Material ? "Materials"
                                                                                                          : "Textures"));
                                }),
            "Every imported member must be saved in the selected folder in the secondary content root.");
    require(database.find(composition)->import_provenance->fingerprint == fingerprint &&
                database.find(texture)->get<assets::Texture2DAsset>()->extent == assets::TextureExtent{1, 1},
            "Saved source provenance and native image dimensions must round-trip.");
    check_snapshot(fixture / "Original offline/Model/sample.gltf");
    for (auto const& member : database.records()) {
        if (member.import_provenance && member.import_provenance->group == group && member.id != composition) {
            require(member.import_provenance->snapshot.files.empty(), "Only the root may own the source snapshot.");
        }
    }
    for (auto const& entry : std::filesystem::recursive_directory_iterator(project_path.parent_path())) {
        auto const name = entry.path().filename();
        require(name != "sample.gltf" && name != "mesh.bin" && name != "parent.png", "The project must not install loose source copies.");
    }
    const auto repeat = assets::apply_native_import(
        database, assets::read_project_import(database, upstream, assets::AssetKind::Scene, {.existing = composition}),
        {.project_root = project_path.parent_path(), .existing = composition});
    require(database.find(removed_mesh)->get<assets::StaticMeshAsset>()->collision == assets::SharedCollision::Sphere,
            "Project-owned meshes must keep the original collision setting on reopen and reimport with different defaults.");
    require(repeat.asset == composition && !repeat.replace_hierarchy,
            "Project-owned reimport must load its owned sidecars and preserve an unchanged hierarchy after reopen.");

    auto edited = *database.find(composition)->get<assets::SceneAsset>();
    edited.graph.patch<NameComponent>(edited.graph.entities().front(), [](auto& name) { name.value = "Designer root"; });
    database.replace(composition, edited);
    auto        relink = assets::apply_native_import(database, assets::read_native_import(replacement, assets::AssetKind::Scene, true),
                                                     {.project_root = project_path.parent_path(), .existing = composition, .relink = true});
    auto const* new_mesh = database.find(database.find(composition)->source, "mesh:name:Mount");
    require(new_mesh && new_mesh->folder == group_folder / "Meshes" && database.find(removed_mesh)->folder == group_folder / "Meshes",
            "Relinking adds new members beside an existing group and leaves retained assets in place.");
    require(new_mesh->get<assets::StaticMeshAsset>()->collision == assets::SharedCollision::Bounds,
            "New source members must use the current collision defaults.");
    require(relink.asset == composition && relink.replace_hierarchy && database.find(composition)->import_provenance->group == group &&
                database.find(composition)->source != upstream &&
                database.find(texture)->get<assets::Texture2DAsset>()->extent == assets::TextureExtent{1, 1} &&
                database.find(composition)->get<assets::SceneAsset>()->graph.record_at(0).name == edited.graph.record_at(0).name &&
                database.find(removed_mesh) &&
                std::ranges::any_of(relink.diagnostics,
                                    [](const auto& message) { return message.find("Source object missing") != std::string::npos; }) &&
                std::ranges::any_of(relink.diagnostics,
                                    [](const auto& message) { return message.find("Index-only source match") != std::string::npos; }),
            "Relink must preserve identities, compatible authored edits, and missing or ambiguous assets.");
    assets::replace_imported_hierarchy(database, std::move(*relink.replace_hierarchy));
    require(database.find(composition)->get<assets::SceneAsset>()->graph.record_at(0).name != edited.graph.record_at(0).name,
            "Explicit hierarchy replacement must publish the staged Composition.");
    check_snapshot(replacement);
    const auto updated_source = database.find(composition)->source;
    require(updated_source == replacement, "Relink must publish the new upstream locator.");
    std::filesystem::rename(fixture / "Relinked", fixture / "Relinked offline");
    assets::apply_native_import(database,
                                assets::read_project_import(database, updated_source, assets::AssetKind::Scene, {.existing = composition}),
                                {.project_root = project_path.parent_path(), .existing = composition, .allow_index_matches = true});
    require(database.find(texture)->get<assets::Texture2DAsset>()->extent == assets::TextureExtent{2, 1},
            "Opting into index-only matches must refresh the image and derive its new dimensions.");
}

} // namespace

TEST(AssetsReimportMaterialAuthoring, BlenderProjectionRefreshKeepsAuthoredEdits) {
    tajs::test::TestDirectory temp;
    auto const                directory = std::filesystem::absolute(temp.path()).lexically_normal();
    std::filesystem::create_directories(directory);
    auto const source = directory / "projection.gltf";
    platform::write_png(directory / "parent.png", 1, 1, {240, 240, 240, 255});
    write_mesh(source, Fixture::Original);
    assets::AssetDatabase database;
    auto                  model = assets::load_gltf(source);
    model.format = assets::ModelFormat::Blend;
    auto const project = [&](unsigned channel) {
        auto surface = std::make_shared<assets::SurfaceMaterial>(*model.material_sources[0].surface);
        surface->base_color_texture.texcoord = channel;
        surface->normal_texture = surface->base_color_texture;
        model.material_sources[0].surface = surface;
        auto& mesh = model.mesh_sources.at(0);
        auto  definition = std::make_shared<assets::CanonicalMesh>(*mesh.canonical);
        auto& section = definition->indexed.at(0);
        auto  geometry = std::make_shared<assets::MeshAsset>(*section.source);
        geometry->tangent_texcoord = channel;
        section.source = std::move(geometry);
        model.meshes.at(mesh.primitives.at(0)) = std::make_shared<assets::MeshAsset>(assets::build_mesh_section(*definition, 0));
        mesh.canonical = std::move(definition);
    };
    auto publish = [&] {
        assets::NativeImportProposal proposal{};
        proposal.source = assets::read_native_import(source, assets::AssetKind::Scene);
        proposal.source.payload = model;
        proposal.options.refresh = true;
        auto draft = database;
        assets::prepare_native_import(draft, proposal);
        for (auto const& row : proposal.review.rows) {
            ASSERT_FALSE(row.blocking) << row.key << " " << row.detail;
        }
        assets::accept_native_import(draft, proposal);
        database = std::move(draft);
    };
    project(0);
    ASSERT_NO_FATAL_FAILURE(publish());
    auto const* beacon = database.find(source, "mesh:name:Beacon");
    ASSERT_NE(beacon, nullptr);
    auto const id = beacon->get<assets::StaticMeshAsset>()->slots.front().material;
    auto       original = database.resolve_authored_material(id).textures.front();
    database.set_material_parameter(id, "roughness", "0.35");
    original.address_u = assets::TextureAddress::Mirror;
    database.set_material_texture(id, "base_color_texture", original);
    project(1);
    ASSERT_NO_FATAL_FAILURE(publish());
    database.validate();
    auto const updated = database.resolve_authored_material(id);
    database.validate_authored_material_geometry(*model.meshes[0], updated);
    original.texcoord = 1;
    EXPECT_EQ(updated.textures.front(), original);
    EXPECT_FLOAT_EQ(updated.surface.roughness, .35F);
    auto const file = directory / "replacement.png";
    platform::write_png(file, 1, 1, {255, 0, 0, 255});
    original.texture = assets::import_texture_asset(database, file, assets::read_texture_source(file, assets::AssetKind::Texture2D));
    database.set_material_texture(id, "base_color_texture", original);
    project(0);
    ASSERT_NO_FATAL_FAILURE(publish());
    database.validate();
    EXPECT_EQ(database.resolve_authored_material(id).textures.front(), original);
}

TEST(AssetsNativeImport, IndexedBoundsContainImportedGeometry) {
    test::TestDirectory temp;
    auto const          directory = std::filesystem::absolute(temp.path());
    auto const          source = directory / "bounds.gltf";
    platform::write_png(directory / "parent.png", 1, 1, {255, 255, 255, 255});
    write_mesh(source, Fixture::Original);
    auto model = assets::load_gltf(source);
    auto geometry = std::make_shared<assets::MeshAsset>(*model.meshes.front());
    ASSERT_EQ(geometry->vertices.size(), 3U);
    geometry->vertices.push_back({.position = {64, 32, -8}});
    geometry->max = {2, 1, 0}; // A conservative bound. The extra vertex is not indexed.
    model.meshes.front() = geometry;

    assets::AssetDatabase catalog;
    auto const            imported = assets::import_model_assets(catalog, source, model);
    ASSERT_EQ(imported.size(), 2U);
    ASSERT_EQ(assets::import_model_assets(catalog, source, model, true), imported);
    auto const record = *catalog.find(imported.front());
    auto const verify = [](assets::MeshAsset const& mesh) {
        ASSERT_EQ(mesh.indices.size(), 3U);
        ASSERT_EQ(mesh.vertices.size(), 4U);
        auto const& a = mesh.vertices.at(mesh.indices[0]).position;
        auto const& b = mesh.vertices.at(mesh.indices[1]).position;
        auto const& c = mesh.vertices.at(mesh.indices[2]).position;
        EXPECT_FLOAT_EQ((b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x), -1.F);
        EXPECT_FLOAT_EQ(mesh.max.x, 2.F);
        EXPECT_FLOAT_EQ(mesh.max.y, 1.F);
    };
    verify(*record.get<assets::StaticMeshAsset>()->primitives.front().mesh);
    auto const project_file = directory / "Bounds.tproject";
    create_native_project(project_file, "Bounds", catalog, {});
    auto const reopened = NativeProject(project_file).asset_store().load(record.id);
    verify(*reopened.get<assets::StaticMeshAsset>()->primitives.front().mesh);

    auto underbounded = std::make_shared<assets::MeshAsset>(*geometry);
    underbounded->max.x = .5F;
    model.meshes.front() = underbounded;
    EXPECT_THROW(static_cast<void>(assets::import_model_assets(catalog, source, model, true)), std::invalid_argument);
    auto out_of_range = std::make_shared<assets::MeshAsset>(*geometry);
    out_of_range->indices[0] = static_cast<std::uint32_t>(out_of_range->vertices.size());
    model.meshes.front() = out_of_range;
    EXPECT_THROW(static_cast<void>(assets::import_model_assets(catalog, source, model, true)), std::invalid_argument);
    EXPECT_TRUE(catalog.find(record.id)->shares_payload(record));
    EXPECT_EQ(catalog.find(record.id)->revision, record.revision);
    verify(*catalog.find(record.id)->get<assets::StaticMeshAsset>()->primitives.front().mesh);
}

TEST(AssetsReimportMaterialAuthoring, Contracts) {
    tajs::test::TestDirectory temp;
    const auto                directory = std::filesystem::absolute(temp.path()).lexically_normal();
    std::filesystem::create_directories(directory);
    const auto source = directory / "sample.gltf";
    platform::write_png(directory / "parent.png", 1, 1, {240, 240, 240, 255});
    write_mesh(source, Fixture::Original);
    check_reimport_and_material_authoring(directory, source);
    check_imported_hierarchy_identity(directory);
    check_project_source_and_relink(directory);
}
