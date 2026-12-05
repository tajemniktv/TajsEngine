#include "engine/assets/native_import.h"
#include "engine/scene/authoring.h"
#include "engine/platform/png.h"
#include "engine/scene/evaluated_world.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
using namespace tajs;
using namespace tajs::scene;

enum class Fixture { Original, Reordered };

void require(bool condition, const char *message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void write_mesh(const std::filesystem::path &path, Fixture fixture) {
    std::ofstream target(path, std::ios::binary | std::ios::trunc);
    constexpr auto beacon = R"({"name":"Beacon","primitives":[{"attributes":{"POSITION":0,"TEXCOORD_0":1,"TEXCOORD_1":1},"material":0}]})";
    constexpr auto bracket = R"({"name":"Bracket","primitives":[{"attributes":{"POSITION":0,"TEXCOORD_0":1,"TEXCOORD_1":1},"material":1}]})";
    target << R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0,1,2]}],"nodes":[)";
    if (fixture == Fixture::Original) {
        target << R"({"name":"Beacon one","mesh":0},{"name":"Bracket","mesh":1},{"name":"Beacon two","mesh":0}],"meshes":[)"
               << beacon << ',' << bracket;
    } else {
        target << R"({"name":"Beacon one","mesh":1},{"name":"Bracket","mesh":0},{"name":"Beacon two","mesh":1}],"meshes":[)"
               << bracket << ',' << beacon;
    }
    target << R"(],"materials":[{"pbrMetallicRoughness":{"roughnessFactor":)"
           << (fixture == Fixture::Original ? "0.8" : "0.4")
           << R"(,"baseColorTexture":{"index":0,"texCoord":1},"metallicFactor":)"
           << (fixture == Fixture::Original ? "0.25" : "0.9")
           << R"(},"extensions":{"KHR_materials_specular":{"specularFactor":)"
           << (fixture == Fixture::Original ? "1" : "0.6")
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

void check_reimport_and_material_authoring(const std::filesystem::path &directory, const std::filesystem::path &source) {
    assets::AssetDatabase database;
    const auto first = assets::import_gltf_assets(database, source, assets::load_gltf(source));
    require(first.size() == 2 && first[0] && first[1] && first[0] != first[1],
            "Named source meshes must import as independent native assets.");
    const auto beacon = first[0];
    const auto original = *database.find(beacon)->get<assets::StaticMeshAsset>();
    const auto slot = original.slots.front().identifier();
    const auto parent = original.slots.front().material;
    const auto original_binding = database.resolve_authored_material(parent).textures.front();
    require(original_binding.texture && original_binding.texcoord == 1 &&
                original_binding.address_u == assets::TextureAddress::Clamp &&
                original_binding.address_v == assets::TextureAddress::Mirror,
            "Import must preserve the authored UV channel and independent addressing axes.");

    const auto image = directory / "authored texture.png";
    platform::write_png(image, 1, 1, {48, 93, 211, 255});
    const auto replacement = assets::import_texture_asset(database, image,
        assets::read_texture_source(image, assets::AssetKind::Texture2D));
    const auto instance = database.create("Beacon paint", assets::MaterialInstanceAsset{.parent = parent});
    auto binding = original_binding;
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
    auto authored = original;
    authored.slots.front().name = "Beacon housing";
    authored.slots.front().material = authored_default;
    authored.collision = assets::SharedCollision::MeshTriangles;
    database.replace(beacon, std::move(authored));
    database.rename(beacon, "Authored Beacon");
    database.move(beacon, L"Custom/Meshes");

    LevelDocument level;
    const auto override_placement = place_asset(level, database, beacon);
    static_cast<void>(place_asset(level, database, beacon));
    apply_asset_edit(level, database, {.operation = AssetOperation::AssignMaterial, .asset = instance,
                                       .slot = 0, .entity = override_placement});
    database.set_material_parameter(parent, "metallic", "0.75");
    write_mesh(source, Fixture::Reordered);
    const auto second = assets::import_gltf_assets(database, source, assets::load_gltf(source), true);
    require(second.size() == 2 && second[0] == first[1] && second[1] == beacon,
            "Reordered named meshes must retain stable native identities.");
    const auto &updated = *database.find(beacon)->get<assets::StaticMeshAsset>();
    require(updated.slots.front().identifier() == slot && updated.slots.front().name == "Beacon housing" &&
                updated.slots.front().material == authored_default &&
                updated.primitives.front().mesh->max.x > original.primitives.front().mesh->max.x,
            "Reimport must refresh geometry without replacing stable material slots or authored defaults.");
    require(updated.collision == assets::SharedCollision::MeshTriangles &&
                database.find(beacon)->name == "Authored Beacon" && database.find(beacon)->folder == L"Custom/Meshes",
            "Reimport must retain the authored collision policy, asset name, and asset folder.");

    const auto world = evaluate_world(level, database);
    const auto &painted = world.sections.at(0);
    const auto &shared = world.sections.at(1);
    require(painted.mesh == shared.mesh && painted.material.metallic == 0.25f && shared.material.metallic == 0.75f,
            "Independent material assignments must preserve shared geometry and inherited authored values.");
    const auto &surface = painted.material;
    require(surface.base_color_texture.texcoord == original_binding.texcoord &&
                surface.base_color_texture.address_u == original_binding.address_u &&
                surface.base_color_texture.address_v == original_binding.address_v &&
                surface.base_color_texture.image == surface.emissive_texture.image &&
                surface.base_color_texture.image == surface.coat_normal_texture.image &&
                surface.base_color_texture.image != shared.material.base_color_texture.image &&
                surface.emission.x == 27 && surface.emission.y == 3 && surface.alpha_cutoff == 0.25f &&
                surface.specular_factor == 1 && surface.index_of_refraction == 1.75f &&
                surface.attenuation_distance_m == 0.25f &&
                surface.unlit,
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

} // namespace

int wmain(int argc, wchar_t **argv) {
    try {
        require(argc == 2, "Expected a project asset test output directory.");
        const auto directory = std::filesystem::absolute(argv[1]).lexically_normal();
        std::filesystem::create_directories(directory);
        const auto source = directory / "sample.gltf";
        platform::write_png(directory / "parent.png", 1, 1, {240, 240, 240, 255});
        write_mesh(source, Fixture::Original);
        check_reimport_and_material_authoring(directory, source);
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
