#include "tests/support/environment.h"
#include "engine/renderer/geometry/terrain_lod.h"
#include "engine/assets/native_asset_codec.h"
#include "engine/platform/tga_image.h"
#include "engine/project/project_authoring_session.h"
#include "engine/scene/authoring.h"
#include "engine/scene/scene_instances.h"
#include "engine/scene/document_validation.h"
#include "engine/scene/procedural_authoring.h"
#include "thirdparty/nlohmann/json.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace tajs;
using namespace DirectX;

using tajs::test::require;

template <class Function> void rejects(Function const& function, char const* message) {
    bool rejected = false;
    try {
        function();
    } catch (std::exception const&) {
        rejected = true;
    }
    require(rejected, message);
}

XMFLOAT3 project(XMFLOAT3 point, XMMATRIX const& transform, scene::Camera const& camera, unsigned width, unsigned height) {
    XMFLOAT3 result{};
    XMStoreFloat3(&result,
                  XMVector3TransformCoord(XMLoadFloat3(&point), transform * camera.view() * camera.projection(float(width) / height)));
    result.x *= width * .5F;
    result.y *= height * .5F;
    return result;
}

void projection_bounds() {
    assets::MeshAsset box;
    box.min = {-2, -1, -3};
    box.max = {2, 2, 3};
    std::array<XMFLOAT4X4, 4U> placements{};
    XMStoreFloat4x4(&placements[0], XMMatrixTranslation(0, 0, 12));
    XMStoreFloat4x4(&placements[1],
                    XMMatrixScaling(-2, .4F, 1.3F) * XMMatrixRotationRollPitchYaw(.6F, .3F, -.2F) * XMMatrixTranslation(3, -2, 18));
    XMStoreFloat4x4(&placements[2],
                    XMMatrixScaling(.6F, 3, -1.7F) * XMMatrixRotationRollPitchYaw(-.7F, .8F, .5F) * XMMatrixTranslation(-4, 3, 22));
    placements[3] = {1, .2F, .1F, 0, .7F, 1.4F, .9F, 0, .2F, .3F, 1, 0, 5, -2, 15, 1};
    unsigned comparisons = 0U;
    for (auto const& transform : placements) {
        scene::EvaluatedStaticMeshSection section;
        section.transform = transform;
        section.bounds = scene::mesh_bounds(box, XMLoadFloat4x4(&transform));
        for (auto kind : {scene::CameraProjection::Perspective, scene::CameraProjection::Orthographic}) {
            scene::Camera camera{.position = {1, 2, -3},
                                 .yaw = .15F,
                                 .pitch = -.08F,
                                 .projection_kind = kind,
                                 .aspect_ratio = 1.7F,
                                 .orthographic_width_m = 19,
                                 .orthographic_height_m = 11,
                                 .roll = .27F};
            for (auto const extent : {std::array{641U, 359U}, std::array{223U, 587U}}) {
                double const bound = renderer::terrain_projected_error(section, camera, extent[0], extent[1], .25F);
                require(std::isfinite(bound) && bound > 0, "The affine projected-error fixture must have a finite positive bound.");
                for (float x : {-1.7F, -.1F, 1.8F}) {
                    for (float y : {-.8F, .3F, 1.5F}) {
                        for (float z : {-2.8F, .2F, 2.7F}) {
                            auto const   first = project({x, y, z}, XMLoadFloat4x4(&transform), camera, extent[0], extent[1]);
                            auto const   second = project({x, y + .25F, z}, XMLoadFloat4x4(&transform), camera, extent[0], extent[1]);
                            double const actual =
                                std::hypot(static_cast<double>(second.x) - first.x, static_cast<double>(second.y) - first.y);
                            require(actual <= bound + .002,
                                    "Pixel error must bound actual projected displacement under rotation, scale, shear and reflection.");
                            ++comparisons;
                        }
                    }
                }
            }
        }
    }
    scene::EvaluatedStaticMeshSection near;
    XMStoreFloat4x4(&near.transform, XMMatrixIdentity());
    near.bounds = {.min = {-1, -1, 0}, .max = {1, 1, 2}};
    require(std::isinf(renderer::terrain_projected_error(near, {}, 640U, 480U, .1F)),
            "A nonzero-error chunk touching the near plane must retain fine geometry.");
    require(renderer::terrain_projected_error(near, {}, 640U, 480U, 0) == 0,
            "Exactly zero geometric error must remain zero even across the near plane.");
    require(std::isinf(renderer::terrain_projected_error(near, {}, 0U, 480U, .1F)),
            "A missing display extent cannot authorize a nonzero projected error.");
    std::cout << "Affine projected-error comparisons: " << comparisons << '\n';
}

scene::RenderWorldSnapshot terrain_world() {
    assets::TerrainSource source{.columns = 33U, .rows = 25U, .width_m = 32, .depth_m = 24, .height_scale_m = 2, .chunk_cells = 8};
    source.heights.resize(source.columns * source.rows);
    for (unsigned z = 0; z < source.rows; ++z) {
        for (unsigned x = 0; x < source.columns; ++x) {
            source.heights[z * source.columns + x] = .2F * std::sin(float(x) * .73F) * std::cos(float(z) * .67F);
        }
    }
    scene::RenderWorldSnapshot world;
    for (auto const& chunk : assets::build_terrain_chunks(source)) {
        scene::EvaluatedStaticMeshSection section;
        section.id = 31;
        section.primitive = static_cast<unsigned>(world.sections.size());
        section.mesh = chunk->levels.front().mesh;
        section.terrain_lods = chunk;
        section.terrain_lod_error_pixels = .5F;
        XMStoreFloat4x4(&section.transform, XMMatrixIdentity());
        section.bounds = scene::mesh_bounds(*section.mesh, XMMatrixIdentity());
        world.sections.push_back(std::move(section));
    }
    return world;
}

void selection() {
    auto                             world = terrain_world();
    scene::Camera                    near{.position = {0, 24, -24}, .pitch = -.785398F};
    scene::Camera                    far{.position = {0, 2000, -2000}, .pitch = -.785398F, .far_distance_m = 10'000};
    renderer::TerrainLodLayout const layout(world);
    auto const                       close = layout.select(world, near, 800U, 600U);
    auto const                       distant = layout.select(world, far, 800U, 600U);
    require(distant.status.chunks == 12U && distant.status.coarsened_chunks > 0U &&
                distant.status.rendered_triangles < close.status.rendered_triangles &&
                distant.status.full_resolution_triangles == 32U * 24U * 2U,
            "Camera distance must select real reduced topology while retaining the authored fine triangle count.");
    auto const full = layout.select(world, far, 800U, 600U, true);
    require(full.status.coarsened_chunks == 0U && full.status.rendered_triangles == full.status.full_resolution_triangles,
            "Independent full-resolution/reference requests must override camera LOD.");
    auto selected = world;
    layout.apply(selected, distant.levels);
    for (std::size_t index = 0U; index < selected.sections.size(); ++index) {
        auto const& original = world.sections[index];
        auto const& section = selected.sections[index];
        require(section.mesh == original.terrain_lods->levels[distant.levels[index]].mesh && section.id == original.id &&
                    section.primitive == original.primitive && section.bounds.min.y == original.bounds.min.y &&
                    section.bounds.max.y == original.bounds.max.y && original.mesh == original.terrain_lods->levels.front().mesh,
                "Applying an LOD must preserve fine bounds, durable section identity and the original picking publication.");
    }
    for (auto& section : world.sections) {
        section.terrain_lod_error_pixels = 0;
    }
    auto const disabled = layout.select(world, far, 800U, 600U);
    require(disabled.status.coarsened_chunks == 0U, "An authored zero pixel budget must explicitly disable LOD.");
}

void native_and_history(std::filesystem::path const& root) {
    using namespace assets;
    using namespace scene;
    auto const directory = std::filesystem::absolute(root) / asset_id_string(new_asset_id());
    auto const path = directory / "Terrain.tproject";
    create_native_project(path, "Terrain regression");
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(path));
    auto const level = session.open_scene(session.project()->startup_scene());
    auto       document = *session.find_scene(level)->document;
    auto       catalog = std::make_shared<AssetDatabase>(*session.database());
    auto const id = create_terrain_asset(*catalog, "Shared terrain");
    auto const entity = place_asset(document, *catalog, id);
    auto const legacy_json = nlohmann::json::parse(encode_native_asset(*catalog->find(id), directory));
    for (auto const& [property, value] :
         std::array{std::pair{"columns", "17"}, std::pair{"rows", "13"}, std::pair{"width_m", "16"}, std::pair{"depth_m", "12"},
                    std::pair{"chunk_cells", "8"}, std::pair{"lod_error_pixels", "3.5"}}) {
        static_cast<void>(apply_asset_edit(
            *catalog, {.operation = AssetOperation::SetTerrainParameter, .asset = id, .property = property, .value = value}));
    }
    session.commit({.scene = level, .document = std::move(document), .database = std::move(catalog)});
    auto const                            before = *session.database()->find(id)->get<StaticMeshAsset>();
    auto const                            expected = std::make_shared<TerrainSource const>(*before.terrain);
    std::vector<TerrainStrokePoint> const points{{-5, -2}, {-3, -1}, {0, 2}, {5, 3}};
    catalog = std::make_shared<AssetDatabase>(*session.database());
    static_cast<void>(apply_asset_edit(*catalog, {.operation = AssetOperation::SculptTerrain,
                                                  .asset = id,
                                                  .terrain_brush = TerrainBrush{.radius_m = 1.5F, .strength_m = .2F},
                                                  .terrain_stroke = points,
                                                  .terrain_stroke_source = expected}));
    session.commit({.database = std::move(catalog)});
    auto const sculpted = *session.database()->find(id)->get<StaticMeshAsset>();
    require(sculpted.terrain != before.terrain && sculpted.primitives.size() == 4U && before.terrain->heights.empty(),
            "A continuous stroke must publish one immutable complete chunk grid without mutating old readers.");
    auto const  collision = shared_collision_geometry(sculpted);
    std::size_t collision_triangles = 0;
    require(collision.has_value(), "Terrain must retain its shared collision contract.");
    for (auto const& primitive : collision->triangles) {
        require(primitive.mesh == primitive.terrain_lods->levels.front().mesh, "Collision must always retain fine terrain geometry.");
        collision_triangles += primitive.mesh->indices.size() / 3U;
    }
    require(collision_triangles == 16U * 12U * 2U, "Camera-independent collision must preserve every authored triangle.");
    session.restore(HistoryDirection::Undo);
    require(session.database()->find(id)->get<StaticMeshAsset>()->terrain == before.terrain,
            "A single Undo must restore every sample changed by the continuous stroke.");
    session.restore(HistoryDirection::Redo);
    require(session.database()->find(id)->get<StaticMeshAsset>()->terrain == sculpted.terrain,
            "A single Redo must recover the exact whole-stroke result.");
    auto       rejected = *session.database();
    auto const original_payload = rejected.find(id)->payload_data();
    rejects(
        [&] {
            static_cast<void>(apply_asset_edit(rejected, {.operation = AssetOperation::SculptTerrain,
                                                          .asset = id,
                                                          .terrain_brush = TerrainBrush{},
                                                          .terrain_stroke = points,
                                                          .terrain_stroke_source = expected}));
        },
        "A preview based on an old source must not overwrite concurrent authored terrain changes.");
    require(rejected.find(id)->payload_data() == original_payload, "A stale gesture must leave the current immutable payload untouched.");
    session.save_all();
    ProjectAuthoringSession reopened;
    reopened.reset(std::make_unique<NativeProject>(path));
    auto const  reopened_level = reopened.open_scene(reopened.project()->startup_scene());
    auto const& saved = *reopened.database()->find(id)->get<StaticMeshAsset>();
    require(saved.terrain == sculpted.terrain && saved.primitives.size() == sculpted.primitives.size(),
            "Native v2 reopen must preserve exact height samples, chunk size and the projected pixel budget.");
    auto const world = extract_render_world(*reopened.find_scene(reopened_level)->document, *reopened.database());
    require(world.sections.size() == 4U && std::ranges::all_of(world.sections,
                                                               [&](auto const& section) {
                                                                   return section.id == entity &&
                                                                          section.terrain_lod_error_pixels == 3.5F &&
                                                                          section.terrain_lods &&
                                                                          section.mesh == section.terrain_lods->levels.front().mesh;
                                                               }),
            "ECS extraction for picking must retain fine section geometry and the native LOD recipe.");
    auto legacy = legacy_json;
    legacy["kind"] = "static_mesh";
    legacy["payload"]["terrain"]["version"] = 1U;
    legacy["payload"]["terrain"].erase("chunk_cells");
    legacy["payload"]["terrain"].erase("lod_error_pixels");
    auto const  old_record = decode_native_asset(legacy.dump(), directory);
    auto const& old = *old_record.get<StaticMeshAsset>();
    require(old.terrain->chunk_cells == 1024U && old.terrain->lod_error_pixels == 0 && old.primitives.size() == 1U &&
                old.primitives.front().mesh->indices.size() == 64U * 64U * 6U,
            "Legacy v1 terrain must keep its original one-section, full-resolution publication without automatic LOD changes.");
    auto const encoded = nlohmann::json::parse(encode_native_asset(*session.database()->find(id), directory));
    for (unsigned const unsupported : {0U, 4U}) {
        auto malformed = encoded;
        malformed["payload"]["terrain"]["version"] = unsupported;
        EXPECT_THROW(static_cast<void>(decode_native_asset(malformed.dump(), directory)), std::runtime_error);
    }
    for (auto const& [property, value] :
         std::array{std::pair{"chunk_cells", 12.0}, std::pair{"lod_error_pixels", -1.0}, std::pair{"lod_error_pixels", 65.0}}) {
        auto malformed = encoded;
        malformed["payload"]["terrain"][property] = value;
        rejects([&] { static_cast<void>(decode_native_asset(malformed.dump(), directory)); },
                "Native v2 load must reject invalid chunk dimensions and error budgets before publishing geometry.");
    }

    auto cutouts = *saved.terrain;
    cutouts.cutout_cells.resize(16U * 12U);
    cutouts.heights.front() = -100.F; // Only the completely cut chunk owns this sample.
    for (unsigned row = 0; row < 8; ++row) {
        std::fill_n(cutouts.cutout_cells.begin() + row * 16U, 8, 1U);
    }
    cutouts.cutout_cells[8U] = 1U;
    auto cut_mesh = saved;
    rebuild_terrain_geometry(cut_mesh, cutouts);
    auto cut_catalog = *reopened.database();
    cut_catalog.replace(id, std::move(cut_mesh));
    auto const  cut_record = decode_native_asset(encode_native_asset(*cut_catalog.find(id), directory), directory);
    auto const& cut_asset = *cut_record.get<StaticMeshAsset>();
    require(cut_asset.terrain == cutouts && cut_asset.primitives.size() == 4U && cut_asset.primitives[0].mesh->indices.empty() &&
                cut_asset.primitives[1].terrain_lods->levels.size() == 1U,
            "Version-three reopen must preserve empty chunk identity and retain fine topology next to cutouts.");
    require(!terrain_surface_height(cutouts, -7.5F, -5.5F) && terrain_surface_height(cutouts, -7.5F, -5.5F, true) &&
                terrain_surface_height(cutouts, 2.F, 2.F),
            "Surface queries must miss cutouts while the fill tool can sample the underlying grid.");
    auto const resized = resize_terrain(cutouts, 33, 25);
    require(terrain_cell_cutout(resized, 15, 15) && !terrain_cell_cutout(resized, 17, 15),
            "Resizing the terrain grid must preserve existing openings in local space.");
    auto       collision_source = cut_asset;
    auto const cut_collision = shared_collision_geometry(collision_source);
    require(cut_collision && cut_collision->minimum.y > cut_asset.primitives.front().mesh->min.y,
            "An empty chunk cannot contribute to triangle collision bounds.");
    collision_source.primitives = {};
    require(cut_collision && cut_collision->triangles.size() == 3U && cut_collision->triangles.front().mesh->indices.size() == 63U * 6U,
            "Mesh-triangle collision must omit both triangles of each cut cell and skip erased chunks.");
    auto  invalid_lod = cut_asset;
    auto& intact = invalid_lod.primitives.back();
    auto  lods = std::make_shared<TerrainChunkGeometry>(*intact.terrain_lods);
    auto  empty = std::make_shared<MeshAsset>(*intact.mesh);
    empty->indices.clear();
    lods->levels.push_back({std::move(empty), lods->levels.back().maximum_error_m});
    intact.terrain_lods = std::move(lods);
    EXPECT_THROW(cut_catalog.replace(id, std::move(invalid_lod)), std::invalid_argument);
    auto const cut_world = extract_render_world(*reopened.find_scene(reopened_level)->document, cut_catalog);
    require(cut_world.sections.size() == 3U && cut_world.sections.front().primitive == 1U &&
                cut_world.sections.front().mesh->indices.size() == 63U * 6U,
            "Render extraction must skip fully cut chunks while retaining the other section ordinals.");
    auto const baked_id =
        apply_asset_edit(cut_catalog, {.operation = AssetOperation::BakeTerrainMesh, .asset = id, .value = "Cave terrain mesh"}).selected;
    auto const  baked_record = decode_native_asset(encode_native_asset(*cut_catalog.find(baked_id), directory), directory);
    auto const& baked = *baked_record.get<StaticMeshAsset>();
    require(baked_id != id && !baked.terrain && baked.primitives.size() == 3U &&
                baked.primitives.front().mesh->indices == cut_asset.primitives[1].mesh->indices && !baked.primitives.front().terrain_lods &&
                baked.slots.front().material == cut_asset.slots.front().material && baked.collision == cut_asset.collision,
            "Baking must keep the authored fine opening, material and collision in an independent ordinary Static Mesh asset.");
    MaterialAsset overlay_material;
    overlay_material.surface.base_color = {.1F, .3F, .2F};
    auto const overlay = cut_catalog.create("Moss", std::move(overlay_material));
    apply_asset_edit(cut_catalog, {.operation = AssetOperation::SetTerrainPaintMaterial, .asset = id, .reference = overlay});
    auto const original_mesh = cut_catalog.find(id)->get<StaticMeshAsset>()->primitives[1U].mesh;
    AssetEdit  paint{.operation = AssetOperation::SculptTerrain,
                     .asset = id,
                     .terrain_brush = TerrainBrush{.mode = TerrainBrushMode::Paint, .radius_m = 2},
                     .terrain_stroke = {{2, 2}}};
    require(apply_asset_edit(cut_catalog, paint).changed, "The material brush must author a new mask.");
    auto const* painted_record = cut_catalog.find(id);
    auto const& painted_asset = *painted_record->get<StaticMeshAsset>();
    auto const  painted = decode_native_asset(encode_native_asset(*painted_record, directory), directory);
    require(painted_asset.terrain == cut_asset.terrain && painted_asset.primitives[1U].mesh == original_mesh &&
                painted.get<StaticMeshAsset>()->paint->weights == painted_asset.paint->weights &&
                painted.get<StaticMeshAsset>()->paint->weights[8U * 17U + 10U] == 128U,
            "Painting must retain native topology and round-trip the authored linear mask.");
    auto const  painted_world = extract_render_world(*reopened.find_scene(reopened_level)->document, cut_catalog);
    auto const& surface = painted_world.sections.front().material.masked_layer;
    require(surface && surface->mask.texcoord == 1U && surface->mask.image == painted_asset.paint->mask && surface->color.y == .3F,
            "Terrain paint must resolve through the ordinary render-world material overlay.");
    auto const weight_image = directory / "Terrain paint weights.exr";
    export_terrain_paint_weights(cut_catalog, id, weight_image);
    paint.terrain_brush->mode = TerrainBrushMode::ErasePaint;
    paint.terrain_brush->paint_strength = 1.F;
    require(apply_asset_edit(cut_catalog, paint).changed && !cut_catalog.find(id)->get<StaticMeshAsset>()->paint->mask,
            "Erasing the painted stroke must restore the unpainted substrate without removing its material choice.");
    auto const      image_name = weight_image.u8string();
    AssetEdit const import_weights{
        .operation = AssetOperation::ImportTerrainPaintWeights, .asset = id, .value = std::string(image_name.begin(), image_name.end())};
    require(apply_asset_edit(cut_catalog, import_weights).changed &&
                cut_catalog.find(id)->get<StaticMeshAsset>()->paint->weights == painted.get<StaticMeshAsset>()->paint->weights &&
                cut_catalog.find(id)->get<StaticMeshAsset>()->primitives[1U].mesh == original_mesh &&
                !apply_asset_edit(cut_catalog, import_weights).changed,
            "The EXR weight map must restore the exact paint bytes without rebuilding terrain or republishing identical weights.");

    MaterialAsset sand_material;
    sand_material.surface.base_color = {.8F, .6F, .3F};
    auto const sand = cut_catalog.create("Sand", std::move(sand_material));
    apply_asset_edit(cut_catalog, {.operation = AssetOperation::SetTerrainPaintMaterial, .asset = id, .reference = sand, .property = "1"});
    paint.terrain_brush->mode = TerrainBrushMode::Paint;
    paint.terrain_brush->paint_layer = 1U;
    require(apply_asset_edit(cut_catalog, paint).changed, "The second overlay must accept independent paint.");
    auto const* layered = cut_catalog.find(id)->get<StaticMeshAsset>();
    auto const  first_weights = layered->paint->weights;
    auto const  second_weights = layered->paint_layers.front().weights;
    auto const  layered_json = encode_native_asset(*cut_catalog.find(id), directory);
    auto const  layered_metadata = inspect_native_asset(layered_json);
    require(std::ranges::contains(layered_metadata.dependencies, sand), "Additional overlay materials must remain native dependencies.");
    auto const layered_record = decode_native_asset(layered_json, directory);
    require(layered_record.get<StaticMeshAsset>()->paint_layers.front().weights == second_weights &&
                layered_record.get<StaticMeshAsset>()->paint->weights == first_weights,
            "Both ordered paint maps must survive native serialization.");
    auto const second_image = directory / "Second paint weights.exr";
    export_terrain_paint_weights(cut_catalog, id, second_image, 1U);
    paint.terrain_brush->mode = TerrainBrushMode::ErasePaint;
    require(apply_asset_edit(cut_catalog, paint).changed, "The selected second layer must erase independently.");
    auto const second_name = second_image.u8string();
    require(apply_asset_edit(cut_catalog, {.operation = AssetOperation::ImportTerrainPaintWeights,
                                           .asset = id,
                                           .property = "1",
                                           .value = std::string(second_name.begin(), second_name.end())})
                    .changed &&
                cut_catalog.find(id)->get<StaticMeshAsset>()->paint_layers.front().weights == second_weights &&
                cut_catalog.find(id)->get<StaticMeshAsset>()->paint->weights == first_weights,
            "Second-layer EXR exchange must preserve the first layer.");
    paint.terrain_brush->mode = TerrainBrushMode::Paint;
    auto const layered_world = extract_render_world(*reopened.find_scene(reopened_level)->document, cut_catalog);
    require(layered_world.sections.front().material.masked_layer2 && layered_world.sections.front().material.masked_layer2->color.x == .8F,
            "The second overlay must reach the render material.");
    auto const baked_layered_id =
        apply_asset_edit(cut_catalog, {.operation = AssetOperation::BakeTerrainMesh, .asset = id, .value = "Layered bake"}).selected;
    auto const* baked_layered = cut_catalog.find(baked_layered_id)->get<StaticMeshAsset>();
    require(!baked_layered->terrain && baked_layered->paint_layers.front().weights == second_weights,
            "Baking must preserve both overlays.");
    apply_asset_edit(cut_catalog, {.operation = AssetOperation::SetTerrainPaintMaterial, .asset = id, .property = "swap"});
    layered = cut_catalog.find(id)->get<StaticMeshAsset>();
    require(layered->paint->material == sand && layered->paint_layers.front().material == overlay &&
                layered->paint->weights == second_weights && layered->paint_layers.front().weights == first_weights,
            "Reordering must move each material together with its weights.");

    apply_asset_edit(cut_catalog,
                     {.operation = AssetOperation::SetTerrainParameter, .asset = id, .property = "paint0.slope_enabled", .value = "true"});
    auto const slope_before = *cut_catalog.find(id)->get<StaticMeshAsset>()->paint;
    auto const slope_source = *cut_catalog.find(id)->get<StaticMeshAsset>()->terrain;
    auto       slope_changed = slope_source;
    slope_changed.heights.resize(static_cast<std::size_t>(slope_changed.columns) * slope_changed.rows);
    for (unsigned z = 0U; z < slope_changed.rows; ++z)
        for (unsigned x = 0U; x < slope_changed.columns; ++x)
            slope_changed.heights[static_cast<std::size_t>(z) * slope_changed.columns + x] = static_cast<float>(x);
    auto const automatic_before = terrain_paint_effective_weights(slope_before, &slope_source);
    auto const automatic_after = terrain_paint_effective_weights(slope_before, &slope_changed);
    require(automatic_before != automatic_after && slope_before.weights == cut_catalog.find(id)->get<StaticMeshAsset>()->paint->weights,
            "Changing the terrain slope must change automatic weights while retaining manual weights.");
    auto const slope_reopened = decode_native_asset(encode_native_asset(*cut_catalog.find(id), directory), directory);
    require(slope_reopened.get<StaticMeshAsset>()->paint->slope_enabled &&
                slope_reopened.get<StaticMeshAsset>()->paint->override_weights == slope_before.override_weights,
            "Slope settings and painted overrides must round-trip.");
    auto const baked_slope_id =
        apply_asset_edit(cut_catalog, {.operation = AssetOperation::BakeTerrainMesh, .asset = id, .value = "Slope bake"}).selected;
    auto const* baked_slope = cut_catalog.find(baked_slope_id)->get<StaticMeshAsset>();
    require(!baked_slope->paint->slope_enabled && baked_slope->paint->weights == automatic_before,
            "Baking must freeze the evaluated slope mask.");

    paint.terrain_brush->paint_channel = TerrainPaintChannel::Tint;
    paint.terrain_brush->paint_tint = {.2F, .4F, .6F};
    paint.terrain_brush->paint_strength = 1.F;
    require(apply_asset_edit(cut_catalog, paint).changed, "Tint painting must create an independent modifier map.");
    auto const tint = cut_catalog.find(id)->get<StaticMeshAsset>()->paint_modifiers->rgba;
    auto const center = (8U * 17U + 10U) * 4U;
    require(tint[center] == 51U && tint[center + 1U] == 102U && tint[center + 2U] == 153U && tint[center + 3U] == 128U,
            "Tint painting must leave roughness neutral.");
    paint.terrain_brush->paint_channel = TerrainPaintChannel::Roughness;
    paint.terrain_brush->paint_roughness = .5F;
    require(apply_asset_edit(cut_catalog, paint).changed, "Roughness painting must update its own channel.");
    auto const modifiers = *cut_catalog.find(id)->get<StaticMeshAsset>()->paint_modifiers;
    require(modifiers.rgba[center] == tint[center] && modifiers.rgba[center + 3U] == 192U, "Roughness painting must preserve tint.");
    require(platform::decode_tga_image(modifiers.image->encoded).pixels == modifiers.rgba,
            "The published linear texture must preserve all modifier channels.");
    auto const modifiers_reopened = decode_native_asset(encode_native_asset(*cut_catalog.find(id), directory), directory);
    require(modifiers_reopened.get<StaticMeshAsset>()->paint_modifiers->rgba == modifiers.rgba,
            "Tint and roughness must round-trip in the native asset.");
    auto const modifiers_world = extract_render_world(*reopened.find_scene(reopened_level)->document, cut_catalog);
    require(modifiers_world.sections.front().material.paint_modifiers.image == modifiers.image,
            "The modifier map must reach the shared render material.");
    paint.terrain_brush->mode = TerrainBrushMode::ErasePaint;
    require(apply_asset_edit(cut_catalog, paint).changed &&
                cut_catalog.find(id)->get<StaticMeshAsset>()->paint_modifiers->rgba[center + 3U] == 128U &&
                cut_catalog.find(id)->get<StaticMeshAsset>()->paint_modifiers->rgba[center] == tint[center],
            "Erasing roughness must retain tint.");

    session.commit({.database = std::make_shared<AssetDatabase>(cut_catalog)});
    auto history_catalog = std::make_shared<AssetDatabase>(*session.database());
    paint.terrain_brush->paint_channel = TerrainPaintChannel::Material;
    paint.terrain_brush->paint_layer = 1U;
    auto const prior_weights = history_catalog->find(id)->get<StaticMeshAsset>()->paint_layers.front().weights;
    require(apply_asset_edit(*history_catalog, paint).changed, "The second overlay erase must form a history edit.");
    auto const erased_weights = history_catalog->find(id)->get<StaticMeshAsset>()->paint_layers.front().weights;
    session.commit({.database = std::move(history_catalog)});
    session.restore(HistoryDirection::Undo);
    require(session.database()->find(id)->get<StaticMeshAsset>()->paint_layers.front().weights == prior_weights,
            "Undo must restore the selected overlay weights.");
    session.restore(HistoryDirection::Redo);
    require(session.database()->find(id)->get<StaticMeshAsset>()->paint_layers.front().weights == erased_weights,
            "Redo must restore the selected overlay erase.");

    auto             foliage_level = *reopened.find_scene(reopened_level)->document;
    auto const       plant = cut_catalog.create("Test plant", StaticMeshAsset{.primitives = {{.mesh = primitive_mesh(PrimitiveKind::Box)}},
                                                                              .slots = {{.name = "Plant", .material = {}}}});
    std::array const foliage_points{TerrainStrokePoint{2, 1}, TerrainStrokePoint{4, 2}};
    TerrainFoliageStroke const scatter{
        .terrain = entity, .mesh = plant, .radius_m = 2, .spacing_m = 1, .erase = false, .points = foliage_points};
    require(edit_terrain_foliage(foliage_level, cut_catalog, scatter) && foliage_level.foliage.size() > 5U &&
                !edit_terrain_foliage(foliage_level, cut_catalog, scatter),
            "The same foliage stroke must produce deterministic positions and avoid duplicates.");
    auto const foliage_record =
        AssetRecord{.id = level, .name = "Foliage", .payload = std::make_shared<AssetPayload const>(SceneAsset{foliage_level})};
    auto const foliage_bytes = encode_native_asset(foliage_record, directory);
    auto       malformed_foliage = nlohmann::json::parse(foliage_bytes);
    malformed_foliage["payload"]["settings"]["foliage"].front().erase("yaw");
    EXPECT_THROW(static_cast<void>(inspect_native_asset(malformed_foliage.dump())), std::invalid_argument);
    EXPECT_THROW(static_cast<void>(decode_native_asset(malformed_foliage.dump(), directory)), std::invalid_argument);
    auto const foliage_metadata = inspect_native_asset(foliage_bytes);
    auto const persisted = decode_native_asset(foliage_bytes, directory).get<SceneAsset>()->graph;
    require(std::ranges::contains(foliage_metadata.dependencies, plant) && persisted.foliage == foliage_level.foliage &&
                persisted.next_entity_id == foliage_level.next_entity_id,
            "Only the Level owns the placed foliage and must retain its mesh references and identities on reopen.");
    auto       invalid_foliage_catalog = cut_catalog;
    auto       flora = *invalid_foliage_catalog.find(plant)->get<StaticMeshAsset>();
    auto const uv0_only = std::make_shared<MeshAsset>(*flora.primitives.front().mesh);
    uv0_only->texcoord_mask = 1U;
    flora.primitives.front().mesh = uv0_only;
    auto const texture = invalid_foliage_catalog.create(
        "Test plant texture", Texture2DAsset{.image = std::make_shared<ImageAsset const>(
                                                 ImageAsset{platform::encode_grayscale_tga({1, 1}, std::array<std::uint8_t, 1>{255})})});
    auto const material = invalid_foliage_catalog.create("Test plant material", MaterialAsset{});
    invalid_foliage_catalog.set_material_texture(material, "base_color_texture", AssetTextureBinding{texture, 1});
    flora.slots.front().material = material;
    invalid_foliage_catalog.replace(plant, std::move(flora));
    EXPECT_THROW(validate_authored_scene(foliage_level, invalid_foliage_catalog), std::runtime_error);
    reopened.commit({.scene = reopened_level, .document = foliage_level, .database = std::make_shared<AssetDatabase>(cut_catalog)});
    reopened.save({DocumentKind::Scene, reopened_level});
    NativeProject foliage_project(path);
    require(foliage_project.read_scene(foliage_project.startup_scene()).get<SceneAsset>()->graph.foliage == persisted.foliage &&
                foliage_project.asset_store().find(plant),
            "Saving a Level must publish a new foliage mesh dependency with its placements.");
    auto const foliage_world = extract_render_world(persisted, cut_catalog);
    auto const instance = foliage_level.foliage.front();
    auto const view = std::ranges::find(foliage_world.sections, instance.id, &EvaluatedStaticMeshSection::id);
    require(view != foliage_world.sections.end() && view->foliage_owner == entity &&
                view->mesh == cut_catalog.find(plant)->get<StaticMeshAsset>()->primitives.front().mesh,
            "Published foliage must use shared mesh geometry, a durable instance ID and the correct terrain owner.");
    auto          linked_catalog = cut_catalog;
    auto const    source = linked_catalog.create("Planted terrain", SceneAsset{persisted});
    SceneDocument linked;
    auto const    first = place_scene_instance(linked, linked_catalog, source, {10, 0, 0});
    place_scene_instance(linked, linked_catalog, source, {-10, 0, 0});
    auto const projection = resolve_scene_instances(linked, linked_catalog);
    EXPECT_EQ(projection.foliage.size(), 2 * persisted.foliage.size());
    EXPECT_EQ(linked.foliage.size(), 0U);
    ASSERT_TRUE(detach_scene_instance(linked, linked_catalog, first));
    EXPECT_EQ(linked.foliage.size(), persisted.foliage.size());
    EXPECT_EQ(resolve_scene_instances(linked, linked_catalog).foliage.size(), persisted.foliage.size());
    auto        lifted_catalog = cut_catalog;
    auto        lifted_mesh = *lifted_catalog.find(id)->get<StaticMeshAsset>();
    auto        lifted = *lifted_mesh.terrain;
    float const elevation = lifted.height_scale_m * .5F;
    for (auto& sample : lifted.heights) {
        sample += .5F;
    }
    rebuild_terrain_geometry(lifted_mesh, std::move(lifted));
    lifted_catalog.replace(id, std::move(lifted_mesh));
    auto const lifted_world = extract_render_world(persisted, lifted_catalog);
    auto const moved = std::ranges::find(lifted_world.sections, instance.id, &EvaluatedStaticMeshSection::id);
    require(moved != lifted_world.sections.end() && std::abs(moved->transform._42 - view->transform._42 - elevation) < .0001F,
            "Foliage must follow edited heights without mutating its saved Level placements.");
    auto erased = persisted;
    auto erase = scatter;
    erase.erase = true;
    require(edit_terrain_foliage(erased, cut_catalog, erase) && erased.foliage.empty(),
            "Erasing the same foliage stroke must remove only its placed mesh instances.");
    std::ranges::fill(cutouts.cutout_cells, 1U);
    cut_mesh = cut_asset;
    rebuild_terrain_geometry(cut_mesh, std::move(cutouts));
    require(!shared_collision_geometry(cut_mesh), "A completely cut terrain contributes no triangle colliders.");
    cut_catalog.replace(id, std::move(cut_mesh));
    require(extract_render_world(foliage_level, cut_catalog).sections.empty(),
            "A completely cut terrain contributes no terrain or anchored foliage render sections.");
    std::cout << "Terrain native/undo fixture: " << directory.string() << '\n';
}
} // namespace

TEST(SceneTerrainLod, ProjectionBounds) { projection_bounds(); }

TEST(SceneTerrainLod, Selection) { selection(); }

TEST(SceneTerrainLod, SparseSourceRows) {
    auto const terrain = terrain_world();
    auto       mixed = terrain;
    auto       mesh = terrain.sections.front();
    mesh.terrain_lods.reset();
    mixed.sections.assign(4096, mesh);
    scene::Camera const              far{.position = {0, 2000, -2000}, .pitch = -.785398F, .far_distance_m = 10'000};
    renderer::TerrainLodLayout const empty(mixed);
    ASSERT_EQ(empty.size(), 0U);
    EXPECT_TRUE(empty.select(mixed, far, 800, 600).levels.empty());
    for (std::size_t i = 0; i < terrain.sections.size(); ++i)
        mixed.sections[1 + 300 * i] = terrain.sections[i];
    renderer::TerrainLodLayout const sparse(mixed);
    ASSERT_EQ(sparse.size(), terrain.sections.size());
    auto const reference = renderer::TerrainLodLayout(terrain).select(terrain, far, 800, 600);
    auto const actual = sparse.select(mixed, far, 800, 600);
    ASSERT_EQ(actual.levels, reference.levels);
    ASSERT_GT(actual.status.coarsened_chunks, 0U);
    sparse.apply(mixed, actual.levels);
    for (std::size_t i = 0; i < terrain.sections.size(); ++i) {
        auto const row = 1 + 300 * i;
        EXPECT_EQ(mixed.sections[row].mesh, terrain.sections[i].terrain_lods->levels[reference.levels[i]].mesh);
        EXPECT_EQ(mixed.sections[row - 1].mesh, mesh.mesh);
        EXPECT_EQ(mixed.sections[row + 1].mesh, mesh.mesh);
    }
    EXPECT_THROW(sparse.apply(mixed, {}), std::invalid_argument);
    mixed.sections[1] = mesh;
    EXPECT_THROW((void)sparse.select(mixed, far, 800, 600), std::invalid_argument);
}

TEST(SceneTerrainLod, NativeAndHistory) {
    tajs::test::TestDirectory temp;
    native_and_history(temp.path());
}
