#include "tests/support/posed_chart.h"
#include "tests/support/canonical_gltf.h"
#include "engine/assets/native_import.h"
#include "engine/project/project_authoring.h"

#include <algorithm>

namespace tajs::test::chart {
using namespace assets;
using namespace scene;

scene::Camera probe_camera() {
    return {.position = {0, 0, camera_z},
            .near_distance_m = near_z,
            .far_distance_m = far_z,
            .projection_kind = scene::CameraProjection::Orthographic,
            .orthographic_width_m = width / 32.F,
            .orthographic_height_m = height / 32.F};
}

Fixture::Fixture(std::filesystem::path const& directory, std::string_view name, bool authored_tangents) {
    auto const source = directory / "Source" / name;
    auto const project_file = directory / "Project/Geometry.tproject";
    write_canonical_gltf(source, authored_tangents);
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

RenderWorldSnapshot Fixture::update() {
    require(update_animation_world(world_, *cache_, database, animation_, nullptr, {}), "The chart lost its animation layout.");
    return world_;
}
} // namespace tajs::test::chart
