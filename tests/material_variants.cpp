#include "engine/assets/gltf.h"
#include "engine/assets/native_asset_codec.h"
#include "engine/assets/native_import.h"
#include "engine/entity_graph/native_graph.h"
#include "engine/project/project_authoring_session.h"
#include "engine/scene/authoring.h"
#include "engine/scene/composition.h"
#include "engine/scene/material_variants.h"
#include "engine/scene/render_world.h"
#include "thirdparty/nlohmann/json.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
using namespace tajs;
using namespace assets;
using namespace scene;
using Json = nlohmann::json;

void require(bool condition, char const* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}
template <class F> void rejects(F&& operation, char const* message) {
    bool rejected = false;
    try {
        operation();
    } catch (std::exception const&) {
        rejected = true;
    }
    require(rejected, message);
}

EntityId named(EntityWorld const& graph, std::string_view name) {
    for (auto entity : graph.entities()) {
        if (graph.get<NameComponent>(entity).value == name) {
            return entity;
        }
    }
    throw std::runtime_error("Missing fixture entity.");
}

void color(RenderWorldSnapshot const& world, EntityId entity, unsigned primitive, DirectX::XMFLOAT3 expected) {
    auto section =
        std::ranges::find_if(world.sections, [&](auto const& value) { return value.id == entity && value.primitive == primitive; });
    require(section != world.sections.end(), "A variant must retain every source primitive.");
    auto const actual = section->material.base_color;
    require(std::abs(actual.x - expected.x) < .0001F && std::abs(actual.y - expected.y) < .0001F &&
                std::abs(actual.z - expected.z) < .0001F,
            "The selected variant must reach the renderer with its expected material.");
}

std::filesystem::path fixture(std::filesystem::path const& directory) {
    std::array<float, 9> positions{0, 0, 0, 1, 0, 0, 0, 1, 0};
    auto const           path = directory / "variants.gltf";
    std::ofstream        binary(directory / "vertices.bin", std::ios::binary);
    binary.write(reinterpret_cast<char const*>(positions.data()), sizeof(positions));
    binary.close();
    auto material = [](std::string name, std::array<float, 4> color) {
        return Json{{"name", name}, {"pbrMetallicRoughness", {{"baseColorFactor", color}, {"metallicFactor", 0}, {"roughnessFactor", 1}}}};
    };
    Json primitive{{"attributes", {{"POSITION", 0}}}, {"material", 0}};
    auto first = primitive, second = primitive;
    first["extensions"]["KHR_materials_variants"]["mappings"] = {{{"material", 1}, {"variants", {0}}}};
    second["extensions"]["KHR_materials_variants"]["mappings"] = {{{"material", 2}, {"variants", {0}}},
                                                                  {{"material", 1}, {"variants", {1}}}};
    Json document{
        {"asset", {{"version", "2.0"}}},
        {"scene", 0},
        {"scenes", {{{"nodes", {0, 3}}}}},
        {"nodes",
         {{{"name", "Assembly"}, {"children", {1, 2}}},
          {{"name", "Case"}, {"mesh", 0}},
          {{"name", "Unmapped"}, {"mesh", 1}},
          {{"name", "Outside"}, {"mesh", 0}}}},
        {"meshes", {{{"name", "Shared defaults"}, {"primitives", {first, second}}}, {{"name", "No mapping"}, {"primitives", {primitive}}}}},
        {"materials", {material("Default", {1, 1, 1, 1}), material("Red", {1, 0, 0, 1}), material("Blue", {0, 0, 1, 1})}},
        {"extensionsUsed", {"KHR_materials_variants"}},
        {"extensionsRequired", {"KHR_materials_variants"}},
        {"extensions", {{"KHR_materials_variants", {{"variants", {{{"name", "Warm"}}, {{"name", "Cool"}}}}}}}},
        {"buffers", {{{"uri", "vertices.bin"}, {"byteLength", sizeof(positions)}}}},
        {"bufferViews", {{{"buffer", 0}, {"byteLength", sizeof(positions)}}}},
        {"accessors",
         {{{"bufferView", 0}, {"componentType", 5126}, {"count", 3}, {"type", "VEC3"}, {"min", {0, 0, 0}}, {"max", {1, 1, 0}}}}}};
    std::ofstream output(path);
    output << document.dump();
    return path;
}

void run(std::filesystem::path const& root) {
    auto const directory = root / asset_id_string(new_asset_id());
    std::filesystem::create_directories(directory);
    auto const source_path = fixture(directory);
    auto const source = load_gltf(source_path);
    require(source.mesh_sources[0].variants.size() == 2 && source.mesh_sources[0].variants[0].bindings.size() == 2,
            "Import must retain every named source variant and primitive mapping.");
    require(source.mesh_sources[1].variants.size() == 2 && source.mesh_sources[1].variants[0].bindings.empty(),
            "Unmapped source meshes must retain the variant definitions so selection can restore defaults.");
    AssetDatabase database;
    auto const    composition = import_model_composition(database, source_path, source);
    auto          graph = database.find(composition)->get<CompositionAsset>()->graph;
    auto const    assembly = named(graph, "Assembly"), object = named(graph, "Case"), unmapped = named(graph, "Unmapped"),
                  outside = named(graph, "Outside");
    auto const    mesh_id = graph.get<StaticMeshComponent>(object).mesh;
    auto const    original_mesh = *database.find(mesh_id)->get<StaticMeshAsset>();
    require(original_mesh.primitives[0].slot != original_mesh.primitives[1].slot,
            "Primitives with identical defaults but different variant mappings cannot collapse into one material slot.");
    auto const red = original_mesh.variants[0].materials[0].material, blue = original_mesh.variants[0].materials[1].material;
    auto const encoded_mesh = encode_native_asset(*database.find(mesh_id), directory);
    auto const restored = decode_native_asset(encoded_mesh, directory);
    auto const metadata = inspect_native_asset(encoded_mesh);
    require(restored.get<StaticMeshAsset>()->variants[0].materials[1].material == blue &&
                std::ranges::contains(metadata.dependencies, red) && std::ranges::contains(metadata.dependencies, blue),
            "Native storage and deferred dependency inspection must retain variant-only materials.");
    auto const unmapped_id = graph.get<StaticMeshComponent>(unmapped).mesh;
    set_material_slot(graph, unmapped, database.find(unmapped_id)->get<StaticMeshAsset>()->slots[0].identifier(), red);
    require(apply_material_variant(graph, database, assembly, "name:Warm"), "The named variant must update the selected subtree.");
    auto world = extract_render_world(graph, database);
    color(world, object, 0, {1, 0, 0});
    color(world, object, 1, {0, 0, 1});
    color(world, unmapped, 0, {1, 1, 1});
    color(world, outside, 0, {1, 1, 1});
    require(material_variant_options(graph, database, assembly).selected_key == "name:Warm",
            "The inspector must infer the active preset from durable slot assignments.");
    require(!apply_material_variant(graph, database, assembly, "name:Warm"),
            "Selecting the same preset cannot create another history edit.");
    require(apply_material_variant(graph, database, assembly, "name:Cool"), "A second preset must apply.");
    world = extract_render_world(graph, database);
    color(world, object, 0, {1, 1, 1});
    color(world, object, 1, {1, 0, 0});
    auto const before_invalid = encode_native_graph(graph);
    rejects([&] { apply_material_variant(graph, database, assembly, "missing"); }, "Unknown variant identities must be rejected.");
    require(encode_native_graph(graph) == before_invalid, "An invalid variant cannot partially change the graph.");
    require(apply_material_variant(graph, database, assembly, ""), "Default must restore ordinary imported slot materials.");
    require(material_variant_options(graph, database, assembly).selected_key == "", "Default selection must be visible in the inspector.");

    require(import_model_composition(database, source_path, load_gltf(source_path), true) == composition,
            "Variant reimport must retain the Composition identity.");
    auto const& reimported = *database.find(mesh_id)->get<StaticMeshAsset>();
    require(reimported.slots[original_mesh.primitives[0].slot].identifier() ==
                    original_mesh.slots[original_mesh.primitives[0].slot].identifier() &&
                reimported.variants[0].materials[1].material == blue,
            "Reimport must preserve durable slot and variant-material identities.");

    auto       level = create_default_level();
    auto const instance = place_composition_instance(level, database, composition);
    auto const project_path = directory / "Variants.tproject";
    auto const level_id = new_asset_id();
    create_native_project(project_path, "Variants", {.id = level_id, .name = "Main", .document = level}, database);
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(project_path));
    auto const opened = session.open_level(session.project()->startup_level());
    auto       draft = *session.find_level(opened)->document;
    auto const projection = resolve_compositions(draft, *session.database());
    auto       edited = projection.graph;
    auto const inherited_assembly = named(edited, "Assembly");
    apply_material_variant(edited, *session.database(), inherited_assembly, "name:Warm");
    require(store_composition_edits(draft, projection, edited),
            "Variant edits on inherited entities must become local Composition overrides.");
    session.commit({.level = opened, .document = std::move(draft)});
    session.restore(HistoryDirection::Undo);
    auto undone = resolve_compositions(*session.find_level(opened)->document, *session.database());
    require(material_variant_options(undone.graph, *session.database(), named(undone.graph, "Assembly")).selected_key == "",
            "One undo must restore all variant slot assignments in the selected subtree.");
    session.restore(HistoryDirection::Redo);
    session.save({DocumentKind::Level, opened});
    NativeProject reopened(project_path);
    auto          reopened_database = reopened.asset_store().load_catalog();
    auto          reopened_level = reopened.read_level(reopened.startup_level()).level.document;
    auto          reopened_graph = resolve_compositions(reopened_level, reopened_database).graph;
    require(reopened_level.get<CompositionInstance>(instance).source == composition &&
                material_variant_options(reopened_graph, reopened_database, named(reopened_graph, "Assembly")).selected_key == "name:Warm",
            "Redo, save and native reopen must retain the selected variant as ordinary local overrides.");
    std::filesystem::remove_all(directory);
}
} // namespace

int main(int argc, char** argv) {
    try {
        run(argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::path("material-variants-test"));
        std::cout
            << "Material variants import, slot isolation, native dependencies, reimport, subtree selection, undo and reopen passed.\n";
        return 0;
    } catch (std::exception const& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
