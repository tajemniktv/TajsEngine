#include "tests/support/posed_chart.h"
#include "tests/support/canonical_gltf.h"
#include "engine/assets/native_import.h"
#include "engine/core/document_json.h"
#include "engine/platform/png.h"
#include "engine/project/project_authoring.h"

#include <algorithm>
#include <fstream>

namespace tajs::test::chart {
using namespace assets;
using namespace scene;

static void paint_cutout(std::filesystem::path const& source, unsigned hole_column);

scene::Camera probe_camera() {
    return {.position = {0, 0, camera_z},
            .near_distance_m = near_z,
            .far_distance_m = far_z,
            .projection_kind = scene::CameraProjection::Orthographic,
            .orthographic_width_m = width / 32.F,
            .orthographic_height_m = height / 32.F};
}

Fixture::Fixture(std::filesystem::path const& directory, std::string_view name, bool authored_tangents,
                 std::optional<unsigned> hole_column) {
    auto const source = directory / "Source" / name;
    auto const project_file = directory / "Project/Geometry.tproject";
    write_canonical_gltf(source, authored_tangents);
    if (hole_column)
        paint_cutout(source, *hole_column);
    {
        create_native_project(project_file, "Canonical glTF test");
        NativeProject project(project_file);
        auto          revisions = project_asset_revisions(project);
        auto          staged = project.asset_store().load_catalog();
        auto const    baseline = staged;
        auto const    imported =
            apply_native_import(staged, read_native_import(source, AssetKind::Scene), {.project_root = project_file.parent_path()});
        scene_id = imported.asset;
        require(static_cast<bool>(scene_id), "Could not import standalone glTF.");
        auto const* mesh = staged.find(source, "mesh:name:Mirrored chart");
        require(mesh != nullptr, "Standalone glTF import did not publish the named mesh.");
        mesh_id = mesh->id;
        write_project_changes(project, baseline, staged, revisions);
    }
    std::filesystem::rename(source.parent_path(), directory / "Source offline");
    require(!std::filesystem::exists(source), "The glTF document and buffers must be offline during reopen.");
    NativeProject project(project_file);
    database = project.asset_store().load_catalog();
    auto const& document = graph();
    auto const  entities = document.entities();
    auto const  chart = std::ranges::find_if(entities, [&](EntityId id) {
        auto const* placement = document.try_get<StaticMeshComponent>(id);
        return placement && placement->mesh == mesh_id;
    });
    require(chart != entities.end(), "The imported Scene lost the Chart entity.");
    entity = *chart;
    require(document.get<NameComponent>(entity).value == "Chart", "Unexpected placement for the imported mesh.");
    require(mesh().canonical != nullptr, "The reopened chart must retain its native mesh definition.");
}

SceneDocument const& Fixture::graph() const {
    auto const* record = database.find(scene_id);
    require(record && record->get<SceneAsset>(), "Missing imported Scene.");
    return record->get<SceneAsset>()->graph;
}

StaticMeshAsset const& Fixture::mesh() const {
    auto const* record = database.find(mesh_id);
    require(record && record->get<StaticMeshAsset>(), "Missing imported mesh.");
    return *record->get<StaticMeshAsset>();
}

RenderWorldSnapshot Fixture::evaluate(float seconds) {
    if (!cache_) {
        world_ = extract_render_world(graph(), database, &animation_, nullptr, {}, {}, {}, ParticleExtraction::Sections, &cache_);
        require(cache_ != nullptr, "Expected the imported chart to support incremental evaluation.");
        require(animation_.playback().size() == 1, "Expected one animation player in the imported Scene.");
        world_.camera = probe_camera();
        if (seconds == 0.F) {
            return world_;
        }
    }
    animation_.seek(animation_.playback().front().entity, seconds);
    return update();
}

RenderWorldSnapshot Fixture::advance(float elapsed_seconds) {
    require(cache_ != nullptr, "Evaluate the initial pose before advancing playback.");
    animation_.play(animation_.playback().front().entity, true);
    require(animation_.advance(elapsed_seconds), "The imported clip did not advance.");
    return update();
}

static void paint_cutout(std::filesystem::path const& source, unsigned hole_column) {
    require(source.extension() == ".gltf" && hole_column < 7, "Expected a standalone chart and a valid mask column.");
    auto const folder = source.parent_path();
    auto       doc = document_json::Json::parse(std::ifstream(source));
    doc["extensionsUsed"] = {"KHR_texture_transform"};
    doc["images"] = {{{"uri", "paint.png"}, {"name", "Paint"}}, {{"uri", "tilt.png"}, {"name", "Tilt"}}};
    doc["samplers"] = {{{"magFilter", 9728}, {"minFilter", 9728}}};
    doc["textures"] = {{{"source", 0}, {"sampler", 0}}, {{"source", 1}, {"sampler", 0}}};
    auto& material = doc["materials"][0];
    auto& binding = material["pbrMetallicRoughness"]["baseColorTexture"];
    binding["index"] = 0;
    binding["extensions"]["KHR_texture_transform"] = {{"texCoord", 1}, {"offset", {1.0625, -.125}}, {"scale", {-1, 1}}};
    material["emissiveTexture"] = {{"index", 0}};
    material["emissiveFactor"] = {1, 1, 1};
    material["normalTexture"] = {{"index", 1}};
    std::ofstream(source) << doc.dump();
    // Odd dimensions keep this source uncompressed. Every texel has a
    // distinct RGB identity, including those rejected by alpha.
    std::vector<std::uint8_t> pixels;
    for (unsigned y = 0; y < 5; ++y) {
        for (unsigned x = 0; x < 7; ++x) {
            pixels.insert(pixels.end(), {static_cast<std::uint8_t>(40 * x), static_cast<std::uint8_t>(50 * y), 20,
                                         static_cast<std::uint8_t>(x == hole_column ? 0 : 255)});
        }
    }
    platform::write_png(folder / "paint.png", 7, 5, std::move(pixels));
    platform::write_png(folder / "tilt.png", 1, 1, {204, 128, 230, 255});
}

RenderWorldSnapshot Fixture::reimport_cutout(unsigned hole_column) {
    auto const source = database.find(scene_id)->source;
    auto const material = mesh().slots.at(0).material;
    auto const previous = database.resolve_material(material).base_color_texture.image;
    require(previous != nullptr, "The original import must include the cutout.");
    write_canonical_gltf(source);
    paint_cutout(source, hole_column);
    auto const    project_file = source.parent_path().parent_path() / "Project/Geometry.tproject";
    NativeProject project(project_file);
    auto          revisions = project_asset_revisions(project);
    auto          staged = database;
    auto const    result = apply_native_import(staged, read_native_import(source, AssetKind::Scene),
                                               {.project_root = project_file.parent_path(), .existing = scene_id});
    require(result.asset == scene_id && !result.replace_hierarchy, "Texture refresh changed the chart hierarchy.");
    write_project_changes(project, database, staged, revisions);
    database = NativeProject(project_file).asset_store().load_catalog();
    require(graph().get<StaticMeshComponent>(entity).mesh == mesh_id, "Texture refresh replaced the chart or mesh.");
    require(mesh().slots.at(0).material == material, "Texture refresh replaced the chart material.");
    auto const current = database.resolve_material(material).base_color_texture.image;
    require(current && !std::ranges::equal(previous->bytes(), current->bytes()), "Reimport did not replace the coverage image.");
    animation_.reset();
    cache_.reset();
    return evaluate(1.F);
}

RenderWorldSnapshot Fixture::update() {
    require(update_animation_world(world_, *cache_, database, animation_, nullptr, {}), "The chart lost its animation layout.");
    return world_;
}
} // namespace tajs::test::chart
