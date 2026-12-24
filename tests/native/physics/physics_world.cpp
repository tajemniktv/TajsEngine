#include "tests/support/environment.h"
#include "engine/assets/asset_database.h"
#include "engine/assets/terrain.h"
#include "engine/assets/collision.h"
#include "engine/assets/primitive_mesh.h"
#include "engine/physics/physics_world.h"
#include "engine/runtime/level_simulation.h"
#include "engine/scene/authoring.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <future>
#include <latch>
#include <stdexcept>

namespace {
using namespace tajs;
using namespace DirectX;
void box(scene::SceneDocument& level, XMFLOAT3 center, XMFLOAT3 size) {
    scene::EntityRecord entity{.name = "Collider", .position = center};
    entity.components.collider = scene::ColliderComponent{.dimensions_m = size};
    level.insert(std::move(entity));
}
}

TEST(PhysicsWorld, CachedAssetShapesDriveDynamicsAndSceneQueries) {
    using enum assets::SharedCollision;
    assets::AssetDatabase database;
    scene::SceneDocument  level;
    box(level, {0, -.5F, 0}, {32, 1, 16});
    assets::StaticMeshAsset asset{.primitives = {{.mesh = assets::primitive_mesh(assets::PrimitiveKind::Box)}},
                                  .slots = {{.name = "Surface", .material = {}, .id = {}, .source_key = {}}},
                                  .collision = ConvexHull};
    auto                    id = database.create("Hull", asset);
    auto                    entity = scene::place_asset(level, database, id, {6, 1, 0});
    physics::PhysicsWorld   world(level, database);
    auto                    hit = world.cast_segment({6, 3, 0}, {6, 0, 0});
    ASSERT_TRUE(hit);
    EXPECT_EQ(hit->entity, entity);
    EXPECT_NEAR(hit->fraction, .5F, .002F);
    auto old = assets::request_collision(asset).get();
    ASSERT_TRUE(old);
    EXPECT_EQ(old, assets::require_collision(asset));
    auto rebuilt = assets::request_collision(asset, true).get();
    EXPECT_NE(old, rebuilt);
    EXPECT_EQ(rebuilt, assets::require_collision(asset));
    asset.primitives.front().mesh = assets::primitive_mesh(assets::PrimitiveKind::Sphere);
    EXPECT_NE(rebuilt, assets::require_collision(asset));
    asset.primitives.front().mesh = assets::primitive_mesh(assets::PrimitiveKind::Box);
    float x = -6;
    for (auto mode : {Bounds, Sphere, ConvexHull, Compound}) {
        asset.collision = mode;
        auto body = world.create_dynamic_mesh(asset, {x, 3, 0});
        auto dynamic = world.cast_segment({x, 5, 0}, {x, 0, 0});
        ASSERT_TRUE(dynamic);
        EXPECT_EQ(dynamic->dynamic_body, body);
        for (unsigned i = 0; i < 120; ++i)
            world.step(1.F / 60);
        EXPECT_NEAR(world.body_position(body).y, mode == Sphere ? .866F : .5F, .06F);
        x += 3;
    }
    for (auto mode : {MeshTriangles, SimplifiedMesh, None}) {
        asset.collision = mode;
        EXPECT_THROW(world.create_dynamic_mesh(asset, {0, 2, 0}), std::invalid_argument);
    }
    asset.collision = SimplifiedMesh;
    asset.primitives.front().mesh = assets::primitive_mesh(assets::PrimitiveKind::Sphere);
    auto simple = assets::require_collision(asset);
    ASSERT_TRUE(simple);
    EXPECT_LT(simple->geometry.triangles.front().mesh->indices.size(), asset.primitives.front().mesh->indices.size());
    EXPECT_EQ(assets::require_collision(asset, true)->geometry.triangles.front().mesh, asset.primitives.front().mesh);
}

TEST(PhysicsWorld, ScaledSphereAndRotatedChildBoxUseAuthoredShapes) {
    assets::AssetDatabase database;
    scene::SceneDocument  level;
    scene::EntityRecord   parent{.name = "Rotated parent"};
    XMStoreFloat4x4(&parent.local_basis, XMMatrixRotationY(XMConvertToRadians(30.F)));
    scene::EntityRecord plank{.name = "Plank", .parent = level.insert(std::move(parent))};
    XMStoreFloat4x4(&plank.local_basis, XMMatrixScaling(4.F, .5F, .6F) * XMMatrixRotationY(XMConvertToRadians(15.F)));
    plank.components.collider = scene::ColliderComponent{};
    level.insert(std::move(plank));
    scene::EntityRecord sphere{.name = "Sphere", .position = {-4, 0, 0}};
    XMStoreFloat4x4(&sphere.local_basis, XMMatrixScaling(2, 2, 2));
    sphere.components.collider = scene::ColliderComponent{.kind = scene::ColliderComponent::Kind::Sphere, .mesh = {}};
    level.insert(std::move(sphere));
    physics::PhysicsWorld world(level, database);
    constexpr XMFLOAT3    size{.12F, .12F, .12F};
    auto const            on_plank = world.create_dynamic_box({.85F, 2, -.85F}, size);
    auto const            off_plank = world.create_dynamic_box({.85F, 2, .85F}, size);
    auto const            on_sphere = world.create_dynamic_box({-4, 2, 0}, size);
    auto const            off_sphere = world.create_dynamic_box({-3.1F, 2, .9F}, size);
    for (int tick = 0; tick < 60; ++tick) {
        world.step(1.F / 60.F);
    }
    EXPECT_NEAR(world.body_position(on_plank).y, .31F, .05F);
    EXPECT_NEAR(world.body_position(on_sphere).y, 1.06F, .05F);
    EXPECT_LT(world.body_position(off_plank).y, -1.F);
    EXPECT_LT(world.body_position(off_sphere).y, -1.F);
}

TEST(PhysicsWorld, FixedRuntimeOwnsContactFrictionAndConstraint) {
    using namespace std::chrono_literals;
    assets::AssetDatabase database;
    scene::SceneDocument  level;
    box(level, {0, -.5F, 0}, {40, 1, 20});
    auto replay = [&](bool batched) {
        physics::PhysicsWorld* world = nullptr;
        physics::BodyId        sliding{}, gripping{}, dropping{};
        auto const             drive = [&](scene::SceneDocument&, runtime::FixedTick const& tick) {
            if (tick.index == 1) {
                world->set_body_velocity(sliding, {4, 0, 0});
                world->set_body_velocity(gripping, {4, 0, 0});
            }
            if (tick.index == 6) {
                // Five 20 ms steps under gravity, with a small amount of linear damping.
                EXPECT_NEAR(world->body_velocity(dropping).y, -.981F, .02F);
                EXPECT_NEAR(world->body_position(sliding).x, .4F, .02F);
            }
        };
        runtime::LevelSimulation simulation(level, {}, {.fixed = {drive}});
        EXPECT_EQ(simulation.physics_world(), nullptr);
        world = &simulation.enable_physics(database);
        EXPECT_THROW(simulation.enable_physics(database), std::logic_error);
        sliding = world->create_dynamic_box({0, .2F, -3}, {1, .4F, 1});
        gripping = world->create_dynamic_box({0, .2F, 0}, {1, .4F, 1});
        world->set_body_friction(sliding, 0);
        world->set_body_friction(gripping, 1);
        dropping = world->create_dynamic_box({0, 2.5F, 3}, {.5F, .5F, .5F});
        auto const second = world->create_dynamic_box({2, 2.5F, 3}, {.5F, .5F, .5F});
        world->fix_bodies(dropping, second);
        world->set_body_velocity(second, {1, 0, 0});
        for (int i = 0; i < 10; ++i) {
            if (batched) {
                for (auto elapsed : {1ms, 79ms, 120ms}) {
                    simulation.advance(elapsed);
                }
            } else {
                for (int tick = 0; tick < 10; ++tick) {
                    simulation.advance(20ms);
                }
            }
        }
        auto const a = world->body_position(dropping);
        auto const b = world->body_position(second);
        EXPECT_NEAR(a.y, .25F, .04F);
        EXPECT_NEAR(std::hypot(a.x - b.x, a.y - b.y, a.z - b.z), 2.F, .04F);
        EXPECT_GT(world->body_velocity(sliding).x, 3.4F);
        EXPECT_NEAR(world->body_velocity(gripping).x, 0.F, .1F);
        EXPECT_GT(world->body_position(sliding).x - world->body_position(gripping).x, 4.F);
        EXPECT_EQ(simulation.level().entities().size(), 1U);
        return std::array{a.x, a.y, b.x, b.y, world->body_position(sliding).x, world->body_position(gripping).x};
    };
    auto const regular = replay(false);
    auto const uneven = replay(true);
    EXPECT_EQ(regular, uneven);
    EXPECT_EQ(level.entities().size(), 1U);

    runtime::LevelSimulation slow(level, {.fixed_step = 101ms});
    EXPECT_THROW(slow.enable_physics(database), std::invalid_argument);
    EXPECT_EQ(slow.physics_world(), nullptr);
}

TEST(PhysicsWorld, RuntimeSweepLayerFilterAndTrigger) {
    using namespace std::chrono_literals;
    assets::AssetDatabase database;
    scene::SceneDocument  level;
    box(level, {0, -.5F, 0}, {20, 1, 20});
    box(level, {3, 1, 0}, {.02F, 2, 6});
    runtime::LevelSimulation simulation(level);
    auto&                    world = simulation.enable_physics(database);
    auto const               trigger = world.create_trigger_box({1, 1, 0}, {.3F, 2, 5});
    world.set_layers_collide(0, 2, false);
    auto const solid = world.create_character({0, 0, 0});
    auto const ghost = world.create_character({0, 0, 1}, {.layer = 2});
    EXPECT_THROW(world.create_character({}, {.layer = 0}), std::invalid_argument);
    EXPECT_THROW(world.create_character({}, {.layer = 16}), std::invalid_argument);
    for (auto id : {solid, ghost}) {
        world.set_character_velocity(id, {4, 0, 0});
    }
    for (int i = 0; i < 25; ++i) {
        simulation.advance(20ms);
    }
    auto const events = world.take_character_trigger_events();
    ASSERT_EQ(events.size(), 2U);
    for (auto event : events) {
        EXPECT_EQ(event.character, solid);
        EXPECT_EQ(event.trigger, trigger);
    }
    EXPECT_TRUE(events.front().entered);
    EXPECT_FALSE(events.back().entered);
    // One tick covers two metres. The thin wall sits between both endpoints.
    for (auto id : {solid, ghost}) {
        world.set_character_velocity(id, {100, 0, 0});
    }
    simulation.advance(20ms);
    EXPECT_NEAR(world.character_position(solid).x, 2.69F, .08F);
    EXPECT_NEAR(world.character_position(ghost).x, 4.F, .05F);
    EXPECT_TRUE(world.take_character_trigger_events().empty());
}

TEST(PhysicsWorld, WalkableSlopeAndStairThresholds) {
    using namespace std::chrono_literals;
    assets::AssetDatabase database;
    scene::SceneDocument  level;
    box(level, {0, -.5F, 0}, {20, 1, 20});
    box(level, {3, .1F, -3}, {4, .2F, 2});
    box(level, {3, .35F, -6}, {4, .7F, 2});

    auto mesh = std::make_shared<assets::MeshAsset>();
    mesh->min = {1, 0, 1};
    mesh->max = {6, 2.5F, 7};
    mesh->vertices = {{{1, 0, 1}}, {{6, 2.5F, 1}}, {{1, 0, 7}}, {{6, 2.5F, 7}}};
    mesh->indices = {0, 2, 1, 1, 2, 3};
    auto const ramp =
        database.create("Ramp", assets::StaticMeshAsset{.primitives = {{.mesh = mesh}},
                                                        .slots = {{.name = "Surface", .material = {}, .id = {}, .source_key = {}}},
                                                        .collision = assets::SharedCollision::MeshTriangles});
    scene::place_asset(level, database, ramp);
    runtime::LevelSimulation simulation(level);
    auto&                    world = simulation.enable_physics(database);
    auto const               low = world.create_character({0, 0, -3});
    auto const               high = world.create_character({0, 0, -6});
    auto const               walkable = world.create_character({0, 0, 3}, {.slope_degrees = 35.F});
    auto const               steep = world.create_character({0, 0, 5}, {.slope_degrees = 15.F});
    for (auto id : {low, high, walkable, steep}) {
        world.set_character_velocity(id, {2, 0, 0});
    }
    for (int i = 0; i < 80; ++i) {
        simulation.advance(20ms);
    }
    EXPECT_GT(world.character_position(low).x, 2.F);
    EXPECT_NEAR(world.character_position(low).y, .2F, .08F);
    EXPECT_LT(world.character_position(high).x, .8F);
    EXPECT_GT(world.character_position(walkable).x, 2.F);
    EXPECT_GT(world.character_position(walkable).y, .5F);
    EXPECT_LT(world.character_position(steep).x, 1.1F);
    EXPECT_LT(world.character_position(steep).y, .1F);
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

TEST(PhysicsWorld, IndependentIslandsMatchSensorWorldAtEveryTick) {
    assets::AssetDatabase database;
    scene::SceneDocument  level;
    box(level, {0, -.5F, 0}, {24, 1, 24});
    physics::PhysicsWorld            parallel(level, database), serial(level, database);
    std::array<physics::BodyId, 128> bodies{};
    for (unsigned i = 0; i < bodies.size(); ++i) {
        XMFLOAT3 const center{static_cast<float>(i % 8) * 2.F - 7.F, 2.F + static_cast<float>(i / 64),
                              static_cast<float>(i / 8 % 8) * 2.F - 7.F};
        bodies[i] = parallel.create_dynamic_box(center, {.8F, .8F, .8F});
        ASSERT_EQ(serial.create_dynamic_box(center, {.8F, .8F, .8F}), bodies[i]);
    }
    // A distant sensor exercises contact filtering without touching any island.
    serial.create_trigger_box({100, 100, 100}, {1, 1, 1});
    for (int tick = 0; tick < 90; ++tick) {
        parallel.step(.02F);
        serial.step(.02F);
        for (auto id : bodies) {
            auto const actual = parallel.body_position(id);
            auto const expected = serial.body_position(id);
            ASSERT_EQ(actual.x, expected.x);
            ASSERT_EQ(actual.y, expected.y);
            ASSERT_EQ(actual.z, expected.z);
        }
    }
    EXPECT_NEAR(parallel.body_position(bodies.front()).y, .4F, .05F);
    EXPECT_TRUE(serial.take_trigger_events().empty());
}

TEST(PhysicsWorld, ConcurrentWorldsShareJobBudgetWithoutSharingState) {
    assets::AssetDatabase database;
    scene::SceneDocument  level;
    box(level, {0, -.5F, 0}, {24, 1, 24});
    physics::PhysicsWorld           first(level, database), second(level, database);
    std::array<physics::BodyId, 64> bodies{};
    for (unsigned i = 0; i < bodies.size(); ++i) {
        XMFLOAT3 const center{static_cast<float>(i % 8) * 2.F - 7.F, 2.F, static_cast<float>(i / 8) * 2.F - 7.F};
        bodies[i] = first.create_dynamic_box(center, {.8F, .8F, .8F});
        ASSERT_EQ(second.create_dynamic_box(center, {.8F, .8F, .8F}), bodies[i]);
    }

    // Both worlds share workers and must advance only their own bodies.
    std::latch start(2);
    auto       advance = [&](physics::PhysicsWorld& world, int ticks) {
        start.arrive_and_wait();
        for (int tick = 0; tick < ticks; ++tick) {
            world.step(.02F);
        }
    };
    auto background = std::async(std::launch::async, [&] { advance(second, 16); });
    advance(first, 60);
    background.get();
    for (auto id : bodies) {
        EXPECT_NEAR(first.body_position(id).y, .4F, .05F);
        EXPECT_GT(second.body_position(id).y, 1.F);
        EXPECT_LT(second.body_position(id).y, 2.F);
    }
}

void run_rigid_workload_and_sensors(std::initializer_list<unsigned> populations, bool report_timings) {
    using namespace std::chrono;
    for (unsigned count : populations) {
        assets::AssetDatabase database;
        scene::SceneDocument  level;
        box(level, {0, -.5F, 0}, {120, 1, 120});
        for (bool sensors : {false, true}) {
            physics::PhysicsWorld world(level, database);
            if (sensors)
                world.create_trigger_box({0, 1.8F, 0}, {120, .2F, 120});
            for (unsigned i = 0; i < count; ++i)
                world.create_dynamic_box({float(i % 64) - 32, 2, float(i / 64) - 32}, {.75F, .75F, .75F});
            std::array<double, 80> times{};
            for (auto& time : times) {
                auto begin = steady_clock::now();
                world.step(1.F / 60);
                time = duration<double, std::micro>(steady_clock::now() - begin).count();
            }
            auto events = world.take_trigger_events();
            ASSERT_EQ(events.size(), sensors ? 2 * count : 0);
            if (sensors)
                for (unsigned j = 0; j < count; ++j) {
                    ASSERT_EQ(events[j].body, j);
                    ASSERT_TRUE(events[j].entered);
                    ASSERT_EQ(events[j + count].body, j);
                    ASSERT_FALSE(events[j + count].entered);
                }
            EXPECT_NEAR(world.body_position(count - 1).y, .375F, .05F);
            if (report_timings) {
                std::ranges::sort(times);
                std::cout << "bodies " << count << " sensors " << sensors << " median_us " << times[40] << " p95_us " << times[75] << '\n';
            }
        }
    }
}

TEST(PhysicsWorld, RigidWorkloadScalingAndSensorDelivery) { run_rigid_workload_and_sensors({128U}, false); }

TEST(PhysicsWorld, RigidWorkloadScaling) { run_rigid_workload_and_sensors({128U, 1024U, 4096U}, true); }
