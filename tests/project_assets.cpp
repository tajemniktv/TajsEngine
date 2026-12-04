#include "engine/assets/gltf.h"
#include "engine/scene/document.h"
#include "engine/scene/project_assets.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace tajs;
using namespace tajs::scene;

enum class Fixture { Original, Reordered, Missing };

void require(bool condition, const char *message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void check_roughness() {
    SceneDocument scene;
    scene.objects = {
        {.shape = Shape::Group, .id = 19},
        {.shape = Shape::Box, .id = 42},
        {.shape = Shape::Column, .id = 7},
        {.shape = Shape::PointLight, .id = 3},
    };
    scene.objects[1].material.metallic = 0.25f;
    require(set_material_roughness(scene, 42, 0.0f) && scene.objects[1].material.roughness == 0.0f &&
                scene.objects[1].material.metallic == 0.25f && scene.objects[2].material.roughness == 0.62f,
            "Editing by entity ID must change only the selected geometry's roughness, including zero.");
    require(!set_material_roughness(scene, 42, 0.0f), "An unchanged roughness must be reported as a no-op.");
    require(set_material_roughness(scene, 42, 1.0f), "Roughness must permit the upper bound.");

    const auto reject = [&](EntityId id, float roughness) {
        try {
            static_cast<void>(set_material_roughness(scene, id, roughness));
        } catch (const std::runtime_error &) {
            return;
        }
        throw std::runtime_error("Roughness edit accepted invalid input.");
    };
    for (const auto id : {EntityId{0}, EntityId{19}, EntityId{3}, EntityId{100}}) {
        reject(id, 0.5f);
    }
    for (const auto value : {-0.01f, 1.01f, std::numeric_limits<float>::infinity(),
                             std::numeric_limits<float>::quiet_NaN()}) {
        reject(42, value);
    }
    require(scene.objects[1].material.roughness == 1.0f && scene.objects[0].material.roughness == 0.62f &&
                scene.objects[3].material.roughness == 0.62f,
            "Rejected edits must leave the authored scene unchanged.");
}

void write_mesh(const std::filesystem::path &path, Fixture fixture) {
    std::ofstream target(path, std::ios::binary | std::ios::trunc);
    constexpr auto beacon = R"({"name":"Beacon","primitives":[{"attributes":{"POSITION":0},"material":0}]})";
    constexpr auto bracket = R"({"name":"Bracket","primitives":[{"attributes":{"POSITION":0},"material":1}]})";
    target << R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0,1,2]}],"nodes":[)";
    if (fixture == Fixture::Original) {
        target << R"({"name":"Beacon one","mesh":0},{"name":"Bracket","mesh":1},{"name":"Beacon two","mesh":0}],"meshes":[)"
               << beacon << ',' << bracket;
    } else if (fixture == Fixture::Reordered) {
        target << R"({"name":"Beacon one","mesh":1},{"name":"Bracket","mesh":0},{"name":"Beacon two","mesh":1}],"meshes":[)"
               << bracket << ',' << beacon;
    } else {
        target << R"({"mesh":0},{"mesh":0},{"mesh":0}],"meshes":[)" << beacon;
    }
    target << R"(],"materials":[{"pbrMetallicRoughness":{"roughnessFactor":)"
           << (fixture == Fixture::Original ? "0.8" : "0.4")
           << R"(,"metallicFactor":0.25}},{"pbrMetallicRoughness":{"roughnessFactor":0.6}}],)"
           << R"("buffers":[{"byteLength":36,"uri":"data:application/octet-stream;base64,)"
           << (fixture == Fixture::Original ? "AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAA"
                                            : "AAAAAAAAAAAAAAAAAAAAQAAAAAAAAAAAAAAAAAAAgD8AAAAA")
           << R"("}],"bufferViews":[{"buffer":0,"byteLength":36}],)"
           << R"("accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[2,1,0]}]})";
    target.close();
    require(static_cast<bool>(target), "Could not write the glTF asset fixture.");
}

void check_catalog(const std::filesystem::path &directory, const std::filesystem::path &source) {
    auto startup = directory / "startup.scene";
    Project project{"Asset Lab", startup, {startup}};
    const auto first = register_project_asset(project, source);
    require(first != 0 && register_project_asset(project, directory / "." / source.filename()) == first,
            "Equivalent source paths must reuse the project asset ID.");
    const auto manifest = directory / "project.tajsproject";
    {
        std::ofstream target(manifest, std::ios::binary | std::ios::trunc);
        write_project(target, project, manifest);
        require(static_cast<bool>(target), "Could not write the project fixture.");
    }
    const auto reopened = read_project(manifest);
    require(reopened.assets == project.assets && reopened.next_asset_id == first + 1,
            "Saving and reopening a project must preserve the asset ID and allocator.");
    {
        std::ofstream target(manifest, std::ios::binary | std::ios::trunc);
        target << "tajs_project 3\nstartup_scene \"startup.scene\"\nnext_asset_id 3\n"
                  "asset 1 \"sample.gltf\"\nasset 2 \"Art/../sample.gltf\"\n";
    }
    try {
        static_cast<void>(read_project(manifest));
    } catch (const std::runtime_error &) {
        return;
    }
    throw std::runtime_error("Two project assets cannot use the same normalized source path.");
}

void check_reimport(const std::filesystem::path &directory, const std::filesystem::path &source) {
    auto scene = read_scene(source);
    require(scene.objects.size() == 3 && scene.objects[0].mesh == scene.objects[2].mesh,
            "Import should retain two instances of Beacon.");
    auto &authored = scene.objects[0];
    authored.name = "Edited Beacon";
    authored.position.x = 9.0f;
    const auto id = authored.id;
    const auto old_mesh = authored.mesh;
    require(set_material_roughness(scene, id, 0.2f) &&
                authored.material.roughness == 0.2f && scene.objects[2].material.roughness == 0.8f,
            "An imported material edit must leave other instances of the same primitive inherited.");
    const auto saved = directory / "authored.scene";
    {
        std::ofstream target(saved, std::ios::binary | std::ios::trunc);
        write_scene(target, scene, saved);
        require(static_cast<bool>(target), "Could not write the authored scene fixture.");
    }

    write_mesh(source, Fixture::Reordered);
    const auto reloaded = read_scene(saved);
    require(reloaded.objects[0].mesh_index == 1 && reloaded.objects[0].mesh->source_mesh_name == "Beacon" &&
                reloaded.objects[1].mesh_index == 0 && reloaded.objects[1].mesh->source_mesh_name == "Bracket",
            "A saved scene must resolve named primitives after source reordering.");
    require(reloaded.objects[0].material.roughness == 0.2f && reloaded.objects[2].material.roughness == 0.4f,
            "Only the edited instance should retain a serialized roughness override.");
    const auto fresh = assets::load_gltf(source);
    require(reimport_mesh_asset(scene, source, fresh) == 3, "Reimport should refresh every source instance.");
    require(authored.id == id && authored.name == "Edited Beacon" && authored.position.x == 9.0f &&
                authored.material.roughness == 0.2f && authored.mesh_index == 1 && authored.mesh != old_mesh &&
                authored.mesh == scene.objects[2].mesh && scene.objects[2].material.roughness == 0.4f,
            "Reimport should retain entity edits and update inherited materials and shared geometry.");
    require(authored.mesh->max.x == 2.0f, "Reimport should replace the source geometry.");

    const auto before_failure = authored.mesh;
    write_mesh(source, Fixture::Missing);
    const auto missing = assets::load_gltf(source);
    try {
        static_cast<void>(reimport_mesh_asset(scene, source, missing));
    } catch (const std::runtime_error &) {
        require(authored.id == id && authored.mesh == before_failure && authored.material.roughness == 0.2f,
                "A failed reimport must leave the document unchanged.");
        return;
    }
    throw std::runtime_error("Reimport accepted removal of a referenced source primitive.");
}
} // namespace

int wmain(int argc, wchar_t **argv) {
    try {
        require(argc == 2, "Expected a project asset test output directory.");
        const auto directory = std::filesystem::absolute(argv[1]).lexically_normal();
        std::filesystem::create_directories(directory);
        const auto source = directory / "sample.gltf";
        write_mesh(source, Fixture::Original);
        check_roughness();
        check_catalog(directory, source);
        check_reimport(directory, source);
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
