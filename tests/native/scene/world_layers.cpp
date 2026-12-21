#include "tests/support/environment.h"
#include "engine/assets/mesh_detail.h"
#include "engine/project/project_authoring_session.h"
#include "engine/scene/authoring.h"
#include "engine/scene/document_validation.h"
#include "engine/scene/render_world.h"
#include "engine/scene/scene_instances.h"
#include "engine/scene/terrain_proxy.h"
#include "engine/scene/world_cells.h"

#include <algorithm>
#include <stdexcept>

namespace {
using namespace tajs;
using namespace tajs::scene;

TEST(SceneWorldLayers, GlobalEnvironmentTranslationOnlyMovesSpatialDependents) {
    assets::AssetDatabase database;
    SceneDocument         level;
    auto const            sky = create_entity(level, database, EntityTemplate::Environment, {});
    auto                  before = level;
    ASSERT_TRUE(apply_property_edit(level, {sky, "transform.position.x", "5"}));
    EXPECT_TRUE(same_render_inputs(before, level));
    before = level;
    ASSERT_TRUE(apply_property_edit(level, {sky, "transform.rotation.y", "30"}));
    EXPECT_FALSE(same_render_inputs(before, level));
    ASSERT_TRUE(apply_property_edit(level, {sky, "environment.source", "solid_color"}));
    before = level;
    ASSERT_TRUE(apply_property_edit(level, {sky, "transform.rotation.y", "45"}));
    ASSERT_TRUE(apply_property_edit(level, {sky, "environment.yaw", "60"}));
    EXPECT_TRUE(same_render_inputs(before, level));
    auto const box = create_entity(level, database, EntityTemplate::Box, {});
    reparent(level, box, sky);
    before = level;
    ASSERT_TRUE(apply_property_edit(level, {sky, "transform.position.x", "7"}));
    EXPECT_FALSE(same_render_inputs(before, level));
}

TEST(SceneWorldLayers, RenderInvalidationTracksMembershipAndEffects) {
    assets::AssetDatabase database;
    SceneDocument         level;
    auto const            layer = create_entity(level, database, EntityTemplate::DataLayer, {});
    auto const            emitter = create_entity(level, database, EntityTemplate::ParticleEmitter, {});
    auto const            cloth = create_entity(level, database, EntityTemplate::ClothPanel, {});
    auto                  before = level;
    ASSERT_TRUE(assign_data_layer(level, emitter, layer));
    EXPECT_FALSE(same_render_inputs(before, level));
    before = level;
    ASSERT_TRUE(set_layer_active(level, layer, false));
    EXPECT_FALSE(same_render_inputs(before, level));
    before = level;
    ASSERT_TRUE(apply_property_edit(level, {emitter, "particles.rate", "42"}));
    EXPECT_FALSE(same_render_inputs(before, level));
    before = level;
    ASSERT_TRUE(apply_property_edit(level, {cloth, "cloth.width_m", "3 m"}));
    EXPECT_FALSE(same_render_inputs(before, level));
    before = level;
    ASSERT_TRUE(apply_property_edit(level, {cloth, "name", "Curtain"}));
    EXPECT_TRUE(same_render_inputs(before, level));
}

TEST(SceneWorldLayers, CellMustFitItsAttachedGeometryOnEdit) {
    assets::AssetDatabase database;
    SceneDocument         level;
    auto const            west = create_entity(level, database, EntityTemplate::Terrain, {});
    add_terrain_region(level, database, west, 1, 0);
    auto mesh = std::make_shared<assets::MeshAsset>();
    mesh->vertices.resize(default_world_cell_budget / sizeof(assets::MeshVertex));
    mesh->indices = {0, 1, 2};
    assets::StaticMeshAsset prop{.primitives = {{mesh, 0}}, .slots = {{.name = "Surface", .material = {}}}};
    auto const              heavy = place_asset(level, database, database.create("Large", std::move(prop)));
    reparent(level, heavy, west);
    EXPECT_NO_THROW(validate_authored_scene(level, database));
    EXPECT_THROW(validate_authored_scene(level, database, SceneValidation::Edit), std::invalid_argument);
    reparent(level, heavy, 0);
    EXPECT_NO_THROW(validate_authored_scene(level, database, SceneValidation::Edit));
}

TEST(SceneWorldLayers, ActivationSurvivesHistorySaveAndReopen) {
    test::TestDirectory directory;
    auto const          path = std::filesystem::absolute(directory.path()) / "Town" / "Town.tproject";
    create_native_project(path, "Town");
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(path));
    auto const scene_id = session.open_scene(session.project()->startup_scene());
    auto       level = *session.find_scene(scene_id)->document;
    auto       database = std::make_shared<assets::AssetDatabase>(*session.database());
    auto const layer = create_entity(level, *database, EntityTemplate::DataLayer, {});
    auto const parent = create_entity(level, *database, EntityTemplate::Group, {});
    auto const box = create_entity(level, *database, EntityTemplate::Box, {});
    auto const lamp = create_entity(level, *database, EntityTemplate::PointLight, {});
    auto const persistent = create_entity(level, *database, EntityTemplate::Box, {2, 0, 0});
    reparent(level, box, parent);
    ASSERT_TRUE(apply_property_edit(level, {layer, "name", "Night"}));
    ASSERT_TRUE(apply_property_edit(level, {parent, "layer.member", std::to_string(layer)}));
    ASSERT_TRUE(apply_property_edit(level, {lamp, "layer.member", std::to_string(layer)}));
    session.commit({.scene = scene_id, .document = level, .database = std::move(database)});
    auto const verify = [&](SceneDocument const& document, assets::AssetDatabase const& db, bool active) {
        EXPECT_EQ(document.get<LayerMembershipComponent>(parent).layer, layer);
        EXPECT_EQ(document.get<LayerMembershipComponent>(lamp).layer, layer);
        EXPECT_EQ(document.record(layer).name, "Night");
        auto const world = extract_render_world(document, db);
        EXPECT_EQ(std::ranges::contains(world.sections, box, &EvaluatedStaticMeshSection::id), active);
        EXPECT_EQ(std::ranges::contains(world.lights, lamp, &EvaluatedLight::entity), active);
        EXPECT_TRUE(std::ranges::contains(world.sections, persistent, &EvaluatedStaticMeshSection::id));
    };
    ASSERT_TRUE(apply_property_edit(level, {layer, "layer.active", "false"}));
    session.commit({.scene = scene_id, .document = level});
    session.restore(HistoryDirection::Undo);
    verify(*session.find_scene(scene_id)->document, *session.database(), true);
    session.restore(HistoryDirection::Redo);
    verify(*session.find_scene(scene_id)->document, *session.database(), false);
    session.save_all();
    auto restored = open_scene(path);
    verify(restored.document, restored.assets, false);
    EXPECT_TRUE(set_layer_active(restored.document, layer, true));
    verify(restored.document, restored.assets, true);
    EXPECT_FALSE(session.find_scene(scene_id)->document->get<DataLayerComponent>(layer).active);
}

TEST(SceneWorldLayers, LinkedInstancesRemapLayerReferencesAndRejectInvalidTargets) {
    assets::AssetDatabase database;
    SceneDocument         source;
    auto const            layer = create_entity(source, database, EntityTemplate::DataLayer, {});
    auto const            box = create_entity(source, database, EntityTemplate::Box, {});
    EXPECT_THROW(assign_data_layer(source, box, box), std::invalid_argument);
    EXPECT_THROW(assign_data_layer(source, layer, layer), std::invalid_argument);
    ASSERT_TRUE(assign_data_layer(source, box, layer));
    EXPECT_THROW(remove_entity(source, layer), std::invalid_argument);
    EXPECT_THROW(edit_entity_component(source, layer, ComponentOperation::Remove, "data-layer"), std::invalid_argument);
    EXPECT_EQ(source.get<LayerMembershipComponent>(box).layer, layer);
    auto const    id = database.create("Source", assets::SceneAsset{source});
    SceneDocument root;
    place_scene_instance(root, database, id);
    place_scene_instance(root, database, id, {4, 0, 0});
    auto       live = instantiate_scene(root, database);
    auto const both = extract_render_world(live, database);
    ASSERT_EQ(both.sections.size(), 2U);
    auto const first = both.sections.front().id;
    auto const second = both.sections.back().id;
    auto const controller = live.get<LayerMembershipComponent>(first).layer;
    ASSERT_NE(controller, live.get<LayerMembershipComponent>(second).layer);
    ASSERT_TRUE(set_layer_active(live, controller, false));
    EXPECT_FALSE(entity_visible(live, first));
    EXPECT_TRUE(entity_visible(live, second));
    EXPECT_TRUE(entity_visible(source, box));
    ASSERT_TRUE(assign_data_layer(live, first, 0));
    EXPECT_TRUE(entity_visible(live, first));
}

TEST(SceneWorldLayers, CellTransitionsRetainCrossCellIdentityAndChargeSharedGeometryOnce) {
    assets::AssetDatabase database;
    SceneDocument         level;
    auto const            west = create_entity(level, database, EntityTemplate::Terrain, {});
    auto const            east = add_terrain_region(level, database, west, 1, 0);
    auto const            width = terrain_data(level, database, west)->terrain->width_m;
    edit_entity_component(level, west, ComponentOperation::Attach, "data-layer");
    ASSERT_TRUE(assign_data_layer(level, east, west));
    auto const lamp = create_entity(level, database, EntityTemplate::PointLight, {0, 3, 0});
    reparent(level, lamp, west);
    for (auto cell : {west, west, east}) {
        auto const prop = create_entity(level, database, EntityTemplate::Box, {cell == west ? 0.F : width, 1, 0});
        reparent(level, prop, cell);
    }
    auto const index = index_world_cells(level, database);
    ASSERT_EQ(index.cells.size(), 2U);
    auto const& a = index.cells[0];
    auto const& b = index.cells[1];
    auto const  shared = a.bytes - a.terrain_bytes;
    ASSERT_GT(shared, 0U);
    ASSERT_EQ(shared, b.bytes - b.terrain_bytes);
    auto const both = a.bytes + b.bytes - shared;
    auto const budget = std::max(a.bytes, b.bytes);
    ASSERT_GT(both, budget);
    auto world = extract_render_world(level, database);
    ASSERT_EQ(world.resident_cell_count, 2U);
    ASSERT_EQ(world.resident_cell_bytes, both);
    auto const snapshot = world;
    for (auto cell : {west, east, west}) {
        DirectX::XMFLOAT3 const focus{cell == west ? 0.F : width, 1, 0};
        ASSERT_TRUE(stream_render_cells(world, focus, budget));
        EXPECT_FALSE(stream_render_cells(world, focus, budget));
        EXPECT_EQ(world.resident_cell_count, 1U);
        EXPECT_LE(world.resident_cell_bytes, budget);
        EXPECT_EQ(world.resident_cell_bytes - world.resident_terrain_bytes, shared);
        EXPECT_TRUE(std::ranges::contains(world.sections, cell, &EvaluatedStaticMeshSection::id));
        EXPECT_EQ(std::ranges::contains(world.lights, lamp, &EvaluatedLight::entity), cell == west);
        EXPECT_EQ(level.get<LayerMembershipComponent>(east).layer, west);
    }
    ASSERT_TRUE(stream_render_cells(world, {}, 0U));
    EXPECT_EQ(world.resident_cell_bytes, 0U);
    EXPECT_TRUE(world.sections.empty());
    ASSERT_TRUE(stream_render_cells(world, {}, both));
    EXPECT_EQ(world.sections.size(), snapshot.sections.size());
    EXPECT_EQ(world.resident_cell_bytes, both);
    ASSERT_TRUE(set_layer_active(level, west, false));
    auto const inactive = extract_render_world(level, database);
    EXPECT_TRUE(inactive.sections.empty());
    EXPECT_TRUE(inactive.lights.empty());
    EXPECT_EQ(inactive.resident_cell_bytes, 0U);
    EXPECT_FALSE(select_world_cells(level, database, {}).contains(east));
    ASSERT_TRUE(set_layer_active(level, west, true));
    EXPECT_EQ(extract_render_world(level, database).resident_cell_bytes, both);
}

TEST(SceneWorldLayers, InactiveMembersDoNotMakeResidentCasterCoverageIncomplete) {
    assets::AssetDatabase database;
    SceneDocument         level;
    auto const            west = create_entity(level, database, EntityTemplate::Terrain, {});
    auto const            east = add_terrain_region(level, database, west, 1, 0);
    auto const            box = create_entity(level, database, EntityTemplate::Box, {});
    edit_entity_component(level, box, ComponentOperation::Attach, "data-layer");
    ASSERT_TRUE(set_layer_active(level, box, false));
    auto world = extract_render_world(level, database);
    ASSERT_EQ(world.resident_cell_count, 2U);
    ASSERT_FALSE(std::ranges::contains(world.sections, box, &EvaluatedStaticMeshSection::id));
    EXPECT_TRUE(world.excluded_cells.empty());
    auto const frozen = world;
    ASSERT_TRUE(stream_render_cells(world, {}, 0U));
    EXPECT_TRUE(world.sections.empty());
    EXPECT_EQ(world.excluded_cells.size(), 2U);
    EXPECT_TRUE(std::ranges::contains(world.excluded_cells, west));
    EXPECT_TRUE(std::ranges::contains(world.excluded_cells, east));
    EXPECT_FALSE(std::ranges::contains(world.excluded_cells, box));
    EXPECT_TRUE(frozen.excluded_cells.empty());
    EXPECT_EQ(frozen.resident_cell_count, 2U);
    ASSERT_TRUE(stream_render_cells(world, {}, frozen.resident_cell_bytes));
    EXPECT_TRUE(world.excluded_cells.empty());
    EXPECT_FALSE(std::ranges::contains(world.sections, box, &EvaluatedStaticMeshSection::id));
    ASSERT_TRUE(set_layer_active(level, box, true));
    EXPECT_TRUE(std::ranges::contains(extract_render_world(level, database).sections, box, &EvaluatedStaticMeshSection::id));
}

TEST(SceneWorldLayers, DistantTerrainProxiesUseSpareBudgetAndRestoreOriginalChunks) {
    assets::AssetDatabase database;
    SceneDocument         level;
    assets::TerrainSource source;
    source.chunk_cells = 32U;
    assets::StaticMeshAsset terrain{.slots = {{.name = "Ground", .material = {}}}};
    assets::rebuild_terrain_geometry(terrain, source);
    auto const west = place_asset(level, database, database.create("Ground", terrain));
    auto const east = add_terrain_region(level, database, west, 1, 0);
    auto const index = index_world_cells(level, database);
    auto       world = extract_render_world(level, database);
    auto const full = world;
    ASSERT_EQ(full.sections.size(), 8U);
    ASSERT_EQ(index.cells.size(), 2U);
    auto const products = index_terrain_proxies(index, world.sections);
    ASSERT_EQ(products.size(), 2U);
    auto const coarse = products.at(east).bytes();
    auto const fine = index.cells.front().bytes;
    ASSERT_EQ(coarse, products.at(west).bytes());
    ASSERT_GT(coarse, 0U);
    ASSERT_LT(coarse, fine);
    auto const budget = fine + coarse;
    ASSERT_TRUE(stream_render_cells(world, {}, budget));
    EXPECT_TRUE(world.proxy_cells.empty());
    EXPECT_EQ(world.sections.size(), 4U);
    world.terrain_cell_proxies = true;
    for (auto near_cell : {west, east, west}) {
        auto const              distant = near_cell == west ? east : west;
        DirectX::XMFLOAT3 const focus{near_cell == west ? 0.F : source.width_m, 1, 0};
        ASSERT_TRUE(stream_render_cells(world, focus, budget));
        ASSERT_EQ(world.proxy_cells, std::vector<EntityId>{distant});
        EXPECT_TRUE(std::ranges::contains(world.excluded_cells, distant));
        EXPECT_EQ(world.resident_cell_count, 1U);
        EXPECT_EQ(world.resident_cell_bytes, budget);
        EXPECT_EQ(world.resident_proxy_bytes, coarse);
        EXPECT_EQ(world.proxy_maximum_error_m, 0.F);
        ASSERT_EQ(world.sections.size(), 5U);
        auto const& proxy = world.sections.back();
        ASSERT_EQ(proxy.id, distant);
        EXPECT_EQ(proxy.static_mesh_lod, 1U);
        EXPECT_FALSE(proxy.terrain_lods);
        EXPECT_EQ(assets::mesh_geometry_bytes(*proxy.mesh), coarse);
        EXPECT_LT(proxy.mesh->indices.size(), source.columns * source.rows * 6U);
        auto const  original = render_cell_sections(*world.cell_source);
        auto const& chunks = products.at(distant).sections;
        ASSERT_EQ(chunks.size(), 4U);
        for (std::size_t i = 0; i < chunks.size(); ++i) {
            EXPECT_EQ(original[chunks[i]].id, distant);
            EXPECT_EQ(original[chunks[i]].primitive, i);
        }
        EXPECT_FALSE(stream_render_cells(world, focus, budget));
    }
    ASSERT_TRUE(stream_render_cells(world, {}, budget - 1U));
    EXPECT_EQ(world.resident_cell_bytes, fine);
    EXPECT_TRUE(world.proxy_cells.empty());
    ASSERT_TRUE(stream_render_cells(world, {}, full.resident_cell_bytes));
    ASSERT_EQ(world.sections.size(), full.sections.size());
    for (std::size_t i = 0; i < full.sections.size(); ++i) {
        EXPECT_EQ(world.sections[i].mesh, full.sections[i].mesh);
        EXPECT_EQ(world.sections[i].primitive, full.sections[i].primitive);
    }
}
} // namespace
