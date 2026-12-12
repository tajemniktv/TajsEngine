#include "tests/support/environment.h"
#include "engine/assets/asset_database.h"
#include "engine/assets/terrain.h"
#include "engine/physics/physics_world.h"
#include "engine/scene/authoring.h"

#include <algorithm>
#include <cmath>

namespace {
using namespace tajs;
using namespace DirectX;
void box(scene::SceneDocument& level, XMFLOAT3 center, XMFLOAT3 size) {
    scene::EntityRecord entity{.name = "Collider", .position = center};
    entity.components.collider = scene::ColliderComponent{.dimensions_m = size};
    level.insert(std::move(entity));
}
}

TEST(PhysicsWorld, GravityContactAndWall) {
    assets::AssetDatabase database;
    scene::SceneDocument  level;
    box(level, {0, -.5F, 0}, {20, 1, 20});
    box(level, {2, 1, 0}, {.04F, 2, 4});
    physics::PhysicsWorld world(level, database);
    auto                  body = world.create_dynamic_box({-2, 3, 0}, {1, 1, 1});
    auto                  character = world.create_character({0, 1, 0});
    world.set_character_velocity(character, {2, 0, 0});
    for (int i = 0; i < 180; ++i)
        world.step(1.F / 60.F);
    EXPECT_NEAR(world.body_position(body).y, .5F, .08F);
    EXPECT_TRUE(world.character_grounded(character));
    auto position = world.character_position(character);
    EXPECT_NEAR(position.y, 0.F, .12F);
    EXPECT_GT(position.x, .5F);
    EXPECT_LT(position.x, 1.8F);
}

TEST(PhysicsWorld, CharacterTriggerEnterExit) {
    assets::AssetDatabase database;
    scene::SceneDocument  level;
    box(level, {0, -.5F, 0}, {20, 1, 20});
    physics::PhysicsWorld world(level, database);
    auto                  trigger = world.create_trigger_box({1, 1, 0}, {.4F, 2, 2});
    auto                  character = world.create_character({0, 0, 0});
    world.set_character_velocity(character, {2, 0, 0});
    for (int i = 0; i < 120; ++i)
        world.step(1.F / 60.F);
    auto events = world.take_character_trigger_events();
    EXPECT_EQ(events.size(), 2U);
    if (events.size() == 2U) {
        EXPECT_EQ(events[0].trigger, trigger);
        EXPECT_EQ(events[0].character, character);
        EXPECT_TRUE(events[0].entered);
        EXPECT_FALSE(events[1].entered);
    }
    EXPECT_GT(world.character_position(character).x, 3.F);
}

TEST(PhysicsWorld, TerrainCaveSeamInBothDirections) {
    assets::AssetDatabase database;
    assets::TerrainSource source{.columns = 9, .rows = 9, .width_m = 8, .depth_m = 8, .heights = {}};
    source.cutout_cells.resize(64);
    std::fill_n(source.cutout_cells.begin(), 32, 1U);
    assets::StaticMeshAsset terrain{.slots = {{.name = "Ground", .material = {}}}, .collision = assets::SharedCollision::MeshTriangles};
    rebuild_terrain_geometry(terrain, source);
    auto terrain_id = database.create("Terrain", terrain);
    auto mesh = std::make_shared<assets::MeshAsset>();
    mesh->min = {-2, -.15F, -6};
    mesh->max = {2, -.15F, 0};
    mesh->vertices = {{{-2, -.15F, -6}}, {{2, -.15F, -6}}, {{-2, -.15F, 0}}, {{2, -.15F, 0}}};
    mesh->indices = {0, 2, 1, 1, 2, 3};
    auto                 cave = database.create("Cave", assets::StaticMeshAsset{.primitives = {{.mesh = mesh}},
                                                                                .slots = {{.name = "Floor", .material = {}}},
                                                                                .collision = assets::SharedCollision::MeshTriangles});
    scene::SceneDocument level;
    scene::place_asset(level, database, terrain_id);
    scene::place_asset(level, database, cave);
    physics::PhysicsWorld world(level, database);
    auto                  character = world.create_character({0, .1F, 2});
    world.set_character_velocity(character, {0, 0, -2});
    for (int i = 0; i < 120; ++i)
        world.step(1.F / 60.F);
    auto cave_position = world.character_position(character);
    EXPECT_LT(cave_position.z, -1.F);
    EXPECT_NEAR(cave_position.y, -.15F, .15F);
    world.set_character_velocity(character, {0, 0, 2});
    for (int i = 0; i < 120; ++i)
        world.step(1.F / 60.F);
    auto terrain_position = world.character_position(character);
    EXPECT_GT(terrain_position.z, 1.F);
    EXPECT_NEAR(terrain_position.y, 0.F, .15F);
    EXPECT_TRUE(world.character_grounded(character));
}

TEST(PhysicsWorld, ConstraintLayersAndTriggerEvents) {
    assets::AssetDatabase database;
    scene::SceneDocument  level;
    box(level, {-1, -.5F, 0}, {2, 1, 4});
    physics::PhysicsWorld world(level, database);
    auto                  supported = world.create_dynamic_box({-1, 1, 0}, {.5F, .5F, .5F});
    auto                  suspended = world.create_dynamic_box({.5F, 1, 0}, {.5F, .5F, .5F});
    world.fix_bodies(supported, suspended);
    auto trigger = world.create_trigger_box({3, 0, 0}, {2, 1, 2});
    world.set_layers_collide(0, 2, false);
    auto falling = world.create_dynamic_box({3, 2, 0}, {.5F, .5F, .5F}, 1, 2);
    for (int i = 0; i < 60; ++i)
        world.step(1.F / 60.F);
    auto a = world.body_position(supported);
    auto b = world.body_position(suspended);
    EXPECT_NEAR(std::hypot(a.x - b.x, a.y - b.y, a.z - b.z), 1.5F, .08F);
    EXPECT_LT(world.body_position(falling).y, 0.F);
    EXPECT_TRUE(world.take_trigger_events().empty());
    world.set_layers_collide(0, 2, true);
    auto passing = world.create_dynamic_box({3, 2, 0}, {.5F, .5F, .5F});
    for (int i = 0; i < 90; ++i)
        world.step(1.F / 60.F);
    auto events = world.take_trigger_events();
    EXPECT_TRUE(std::ranges::any_of(events, [&](auto e) { return e.trigger == trigger && e.body == passing && e.entered; }));
    EXPECT_TRUE(std::ranges::any_of(events, [&](auto e) { return e.trigger == trigger && e.body == passing && !e.entered; }));
}

TEST(PhysicsWorld, StreamingLoadsUnloadsAndReloadsTerrainCollision) {
    assets::AssetDatabase   database;
    assets::TerrainSource   source{.columns = 9, .rows = 9, .width_m = 8, .depth_m = 8, .heights = {}};
    assets::StaticMeshAsset terrain{.slots = {{.name = "Ground", .material = {}}}, .collision = assets::SharedCollision::MeshTriangles};
    rebuild_terrain_geometry(terrain, source);
    auto                 id = database.create("Terrain", terrain);
    scene::SceneDocument level;
    auto                 original = scene::place_asset(level, database, id);
    scene::add_terrain_region(level, database, original, 1, 0);
    auto index = scene::index_world_cells(level, database);
    ASSERT_EQ(index.cells.size(), 2U);
    auto budget = std::max(index.cells[0].bytes, index.cells[1].bytes);
    ASSERT_LT(budget, index.cells[0].bytes + index.cells[1].bytes);
    physics::PhysicsWorld world(level, database, {0, 0, 0}, budget);
    EXPECT_LE(world.resident_terrain_bytes(), budget);
    auto first = world.create_character({0, 1, 0});
    for (int i = 0; i < 60; ++i)
        world.step(1.F / 60.F);
    EXPECT_TRUE(world.character_grounded(first));
    world.update_streaming({8, 0, 0});
    EXPECT_LE(world.resident_terrain_bytes(), budget);
    auto unloaded = world.create_character({0, 1, 0});
    for (int i = 0; i < 60; ++i)
        world.step(1.F / 60.F);
    EXPECT_LT(world.character_position(unloaded).y, -1.F);
    world.update_streaming({0, 0, 0});
    auto reloaded = world.create_character({0, 1, 0});
    for (int i = 0; i < 60; ++i)
        world.step(1.F / 60.F);
    EXPECT_TRUE(world.character_grounded(reloaded));

    auto const layer = scene::create_entity(level, database, scene::EntityTemplate::DataLayer, {});
    ASSERT_TRUE(scene::assign_data_layer(level, original, layer));
    ASSERT_TRUE(scene::set_layer_active(level, layer, false));
    physics::PhysicsWorld disabled(level, database, {0, 0, 0}, budget);
    auto const            falling = disabled.create_character({0, 1, 0});
    for (int i = 0; i < 60; ++i) {
        disabled.step(1.F / 60.F);
    }
    EXPECT_LT(disabled.character_position(falling).y, -1.F);
}
