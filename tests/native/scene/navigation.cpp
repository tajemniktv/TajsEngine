#include "tests/native/scene/scene_fixture.h"
#include "tests/support/environment.h"
#include "engine/assets/asset_database.h"
#include "engine/assets/terrain.h"
#include "engine/runtime/navigation_agent.h"
#include "engine/scene/authoring.h"
#include "engine/scene/navigation.h"
#include "engine/scene/document.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <iostream>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace {
using namespace tajs;
using namespace DirectX;

std::shared_ptr<assets::MeshAsset const> floor_mesh() {
    auto mesh = std::make_shared<assets::MeshAsset>();
    mesh->min = {-2, -.15F, -6};
    mesh->max = {2, -.15F, 0};
    mesh->vertices = {{{-2, -.15F, -6}}, {{2, -.15F, -6}}, {{-2, -.15F, 0}}, {{2, -.15F, 0}}};
    mesh->indices = {0, 2, 1, 1, 2, 3};
    return mesh;
}

std::shared_ptr<assets::MeshAsset const> tile_floor(float left, float right, float depth, float y = 0) {
    auto mesh = std::make_shared<assets::MeshAsset>();
    mesh->min = {left, y, 0};
    mesh->max = {right, y, depth};
    mesh->vertices = {{{left, y, 0}}, {{right, y, 0}}, {{left, y, depth}}, {{right, y, depth}}};
    mesh->indices = {0, 2, 1, 1, 2, 3};
    return mesh;
}

std::shared_ptr<assets::MeshAsset const> wall_mesh() {
    auto mesh = std::make_shared<assets::MeshAsset>();
    mesh->min = {0, -.15F, -6};
    mesh->max = {0, 1.65F, 0};
    mesh->vertices = {{{0, -.15F, -6}}, {{0, 1.65F, -6}}, {{0, -.15F, 0}}, {{0, 1.65F, 0}}};
    mesh->indices = {0, 2, 1, 1, 2, 3};
    return mesh;
}

assets::AssetId collision_mesh(assets::AssetDatabase& database, std::string name, std::shared_ptr<assets::MeshAsset const> mesh) {
    return database.create(std::move(name), assets::StaticMeshAsset{.primitives = {{.mesh = std::move(mesh)}},
                                                                    .slots = {{.name = "Surface", .material = {}}},
                                                                    .collision = assets::SharedCollision::MeshTriangles});
}

scene::EntityId box(scene::SceneDocument& level, XMFLOAT3 center, XMFLOAT3 size) {
    auto entity = scene::EntityRecord{.name = "Navigation obstruction", .position = center};
    entity.components.collider = scene::ColliderComponent{.dimensions_m = size};
    return level.insert(std::move(entity));
}
} // namespace

TEST(SceneNavigation, RecastPreservesDisconnectedStackedFloors) {
    assets::AssetDatabase database;
    scene::SceneDocument  level;
    auto const            floor = collision_mesh(database, "Stacked floor", floor_mesh());
    scene::place_asset(level, database, floor);
    scene::place_asset(level, database, floor, {0, 3, 0});
    auto const            surface = scene::bake_navigation(level, database, {.bounds = {{-2, -1, -6}, {2, 6, 0}}});
    scene::NavigationMesh mesh(surface, {}, scene::NavigationBackend::RecastPrototype);
    EXPECT_FALSE(mesh.path({0, -.15F, -1}, {0, -.15F, -5}).empty());
    EXPECT_FALSE(mesh.path({0, 2.85F, -1}, {0, 2.85F, -5}).empty());
    EXPECT_TRUE(mesh.path({0, -.15F, -1}, {0, 2.85F, -5}).empty());
}
TEST(SceneNavigation, RecastAndNativeAgreeOnMovingDoorReachability) {
    using namespace std::chrono;
    assets::AssetDatabase database;
    scene::SceneDocument  level;
    scene::place_asset(level, database, collision_mesh(database, "Room", floor_mesh()));
    auto const floor = scene::bake_navigation(level, database, {.bounds = {{-2, -1, -6}, {2, 3, 0}}, .cell_m = .05F});
    for (auto backend : {scene::NavigationBackend::Native, scene::NavigationBackend::RecastPrototype}) {
        auto const begin = steady_clock::now();
        for (unsigned tick = 0; tick < 32; ++tick) {
            bool const                  closed = tick % 4 == 0;
            float const                 edge = closed ? 0.F : -2.F - .1F * float(tick % 8);
            std::array const            obstacles{scene::Bounds{{-.2F, -1, -6}, {.2F, 1, edge}}};
            scene::NavigationMesh const mesh(floor, obstacles, backend);
            auto const                  route = mesh.path({-1, -.15F, -3}, {1, -.15F, -3});
            ASSERT_EQ(route.empty(), closed);
            for (auto const& point : route)
                EXPECT_NEAR(point.y, -.15F, .011F);
        }
        std::cout << (backend == scene::NavigationBackend::Native ? "Native" : "Recast") << " 32 door rebuilds and queries ms "
                  << duration<double, std::milli>(steady_clock::now() - begin).count() << '\n';
    }
}

TEST(SceneNavigation, RecastStreamsStackedTilesAndRejectsPartialRoutes) {
    assets::AssetDatabase database;
    scene::SceneDocument  level;
    auto const            floor = collision_mesh(database, "Tile floor", tile_floor(0, 32, 16));
    scene::place_asset(level, database, floor);
    scene::place_asset(level, database, floor, {0, 3, 0});
    auto const              surface = scene::bake_navigation(level, database, {.bounds = {{0, -1, 0}, {32, 6, 16}}, .agent_radius_m = 0});
    constexpr auto          backend = scene::NavigationBackend::RecastPrototype;
    constexpr scene::Bounds west{{0, -1, 0}, {24, 6, 16}}, east{{8, -1, 0}, {32, 6, 16}};
    scene::NavigationMesh   first(surface, {}, backend, {.resident = west});
    ASSERT_EQ(first.tile_stats().resident, 6U);
    EXPECT_EQ(first.tile_stats().rebuilt, 6U);
    EXPECT_FALSE(first.path({1, 0, 1}, {23, 0, 15}).empty());
    EXPECT_TRUE(first.path({1, 0, 1}, {27, 0, 15}).empty());
    scene::NavigationMesh second(surface, {}, backend, {.previous = &first, .resident = east});
    EXPECT_EQ(second.tile_stats().resident, 6U);
    EXPECT_EQ(second.tile_stats().reused, 4U);
    EXPECT_EQ(second.tile_stats().rebuilt, 2U);
    EXPECT_TRUE(second.path({1, 0, 1}, {23, 0, 15}).empty());
    EXPECT_FALSE(second.path({9, 0, 1}, {31, 0, 15}).empty());
    EXPECT_FALSE(second.path({9, 3, 1}, {31, 3, 15}).empty());
    EXPECT_TRUE(second.path({9, 3, 1}, {31, 0, 15}).empty());
    // Carve only the last column west of the seam. The adjacent tile's
    // one-column halo must also invalidate, for both rows of tiles.
    std::array const      wall{scene::Bounds{{15.75F, -1, 0}, {16, 1, 16}}};
    scene::NavigationMesh third(surface, wall, backend, {.previous = &second, .resident = east});
    EXPECT_EQ(third.tile_stats().rebuilt, 4U);
    EXPECT_EQ(third.tile_stats().reused, 2U);
    EXPECT_TRUE(third.path({9, 0, 1}, {31, 0, 15}).empty());
    EXPECT_FALSE(third.path({9, 3, 1}, {31, 3, 15}).empty());
    EXPECT_FALSE(second.path({9, 0, 1}, {31, 0, 15}).empty());
    std::stop_source cancel;
    cancel.request_stop();
    EXPECT_THROW((void)scene::NavigationMesh(surface, {}, backend, {.previous = &third, .stop = cancel.get_token()}), std::runtime_error);
    scene::NavigationMesh restored(surface, {}, backend, {.previous = &third, .resident = east});
    EXPECT_FALSE(restored.path({9, 0, 1}, {31, 0, 15}).empty());
    EXPECT_TRUE(third.path({9, 0, 1}, {31, 0, 15}).empty());
    scene::NavigationMesh outside(surface, {}, backend, {.previous = &restored, .resident = scene::Bounds{{32, -1, 0}, {40, 6, 16}}});
    EXPECT_EQ(outside.tile_stats().resident, 0U);
    EXPECT_TRUE(outside.path({9, 0, 1}, {31, 0, 15}).empty());
}

TEST(SceneNavigation, RecastTilePortalsEnforceStepLimit) {
    for (float rise : {.3F, .35F}) {
        assets::AssetDatabase database;
        scene::SceneDocument  level;
        scene::place_asset(level, database, collision_mesh(database, "Low", tile_floor(0, 8, 8)));
        scene::place_asset(level, database, collision_mesh(database, "High", tile_floor(8, 16, 8, rise)));
        auto const surface = scene::bake_navigation(level, database, {.bounds = {{0, -1, 0}, {16, 4, 8}}, .step_m = .3F});
        for (auto backend : {scene::NavigationBackend::Native, scene::NavigationBackend::RecastPrototype}) {
            scene::NavigationMesh mesh(surface, {}, backend);
            EXPECT_EQ(mesh.path({1, 0, 4}, {15, rise, 4}).empty(), rise > .3F);
        }
    }
}

TEST(SceneNavigation, RecastMovingDoorAndStreamingWindowCosts) {
    using namespace std::chrono;
    assets::AssetDatabase database;
    scene::SceneDocument  level;
    scene::place_asset(level, database, collision_mesh(database, "Hall", tile_floor(0, 64, 64)));
    auto const surface = scene::bake_navigation(level, database, {.bounds = {{0, -1, 0}, {64, 4, 64}}});
    ASSERT_EQ(surface.sample_count(), 256U * 256U);
    enum class Mode { Native, Cold, Incremental, Stream };
    for (auto mode : {Mode::Native, Mode::Cold, Mode::Incremental, Mode::Stream}) {
        auto const backend = mode == Mode::Native ? scene::NavigationBackend::Native : scene::NavigationBackend::RecastPrototype;
        std::optional<scene::NavigationMesh> previous;
        std::array<double, 32>               elapsed{};
        std::size_t                          reused = 0, rebuilt = 0, bytes = 0, cache = 0;
        for (unsigned tick = 0; tick <= elapsed.size(); ++tick) {
            // The moving door covers a complete aisle every fourth tick.
            // A 4x4-tile stream moves one tile at a time across the hall.
            bool const       stream = mode == Mode::Stream;
            bool const       closed = tick % 4 == 0;
            float const      width = stream ? 32.F : 64.F;
            float const      x = stream ? 8.F * static_cast<float>(std::min(tick % 8, 8 - tick % 8)) : 0.F;
            float const      middle = x + width * .5F;
            std::array const obstacles{
                scene::Bounds{{middle - .2F, -1, 0}, {middle + .2F, 1, closed ? width : width * .5F + float(tick % 3)}}};
            scene::NavigationTileUpdate update;
            if ((mode == Mode::Incremental || stream) && previous) {
                update.previous = &*previous;
            }
            if (stream) {
                update.resident = scene::Bounds{{x, -1, 0}, {x + width, 4, width}};
            }
            auto const            begin = steady_clock::now();
            scene::NavigationMesh mesh(surface, obstacles, backend, update);
            auto const            path = mesh.path({x + 1, 0, 1}, {x + width - 1, 0, width - 1});
            auto const            end = steady_clock::now();
            ASSERT_EQ(path.empty(), closed);
            if (tick) {
                elapsed[tick - 1] = duration<double, std::milli>(end - begin).count();
                auto const stats = mesh.tile_stats();
                reused += stats.reused;
                rebuilt += stats.rebuilt;
                bytes += stats.detour_bytes;
                cache += stats.cache_bytes;
            }
            previous = std::move(mesh);
        }
        if (mode == Mode::Incremental || mode == Mode::Stream) {
            EXPECT_GT(reused, 0U);
            EXPECT_GT(rebuilt, 0U);
        }
        std::ranges::sort(elapsed);
        constexpr std::array names{"Native", "Cold tiled", "Incremental tiled", "Moving window"};
        std::cout << names[static_cast<unsigned>(mode)] << " 256x256 build + query ms median " << (elapsed[15] + elapsed[16]) * .5
                  << " p95 " << elapsed[30] << " tiles reused/rebuilt " << reused << "/" << rebuilt << " mean Detour payload bytes "
                  << bytes / elapsed.size() << " mean cached payload bytes " << cache / elapsed.size() << '\n';
    }
}

TEST(SceneNavigation, TerrainCaveSeam) {
    assets::AssetDatabase database;
    assets::TerrainSource source{.columns = 9, .rows = 9, .width_m = 8, .depth_m = 8, .heights = {}};
    source.cutout_cells.resize(64);
    std::fill_n(source.cutout_cells.begin(), 32, 1U);
    assets::StaticMeshAsset terrain{.slots = {{.name = "Ground", .material = {}}}, .collision = assets::SharedCollision::MeshTriangles};
    rebuild_terrain_geometry(terrain, source);
    auto const terrain_id = database.create("Cut terrain", terrain);
    auto const floor_id = database.create("Cave floor", assets::StaticMeshAsset{.primitives = {{.mesh = floor_mesh()}},
                                                                                .slots = {{.name = "Floor", .material = {}}},
                                                                                .collision = assets::SharedCollision::MeshTriangles});
    auto       level = scene::create_default_scene();
    scene::place_asset(level, database, terrain_id);
    scene::NavigationSettings const settings{.bounds = {{-4, -1, -6}, {4, 3, 4}}};
    constexpr XMFLOAT3              start{.125F, 0, 3.625F}, goal{.125F, -.15F, -5.625F};
    auto const                      cut = scene::bake_navigation(level, database, settings);
    EXPECT_EQ(cut.sample_count(), 512U);
    EXPECT_TRUE(cut.path(start, goal).empty());
    EXPECT_TRUE(scene::NavigationMesh(cut).path(start, goal).empty());
    EXPECT_TRUE(cut.path(start, {.125F, 0.F, -1.125F}).empty());

    scene::place_asset(level, database, floor_id);
    auto const obstructed = box(level, {.125F, .75F, 1.375F}, {1.F, 1.5F, .75F});
    auto const connected = scene::bake_navigation(level, database, settings);
    auto const recast = scene::NavigationMesh(connected, {}, scene::NavigationBackend::RecastPrototype).path(start, goal);
    ASSERT_FALSE(recast.empty());
    EXPECT_NEAR(recast.front().y, start.y, .011F);
    EXPECT_NEAR(recast.back().y, goal.y, .011F);
    auto const corridor = scene::NavigationMesh(connected).path(start, goal);
    ASSERT_FALSE(corridor.empty());
    EXPECT_FLOAT_EQ(corridor.front().y, start.y);
    EXPECT_FLOAT_EQ(corridor.back().y, goal.y);
    for (std::size_t i = 1; i < corridor.size(); ++i) {
        if (corridor[i].y != corridor[i - 1].y) {
            EXPECT_FLOAT_EQ(corridor[i].x, corridor[i - 1].x);
            EXPECT_FLOAT_EQ(corridor[i].z, corridor[i - 1].z);
            EXPECT_LE(std::abs(corridor[i].y - corridor[i - 1].y), settings.step_m);
        }
    }
    auto const route = connected.path(start, goal);
    ASSERT_FALSE(route.empty());
    EXPECT_FLOAT_EQ(route.front().z, start.z);
    EXPECT_FLOAT_EQ(route.back().z, goal.z);
    EXPECT_FLOAT_EQ(route.back().y, goal.y);
    bool crossed = false, detoured = false;
    for (std::size_t step = 1; step < route.size(); ++step) {
        auto const& before = route[step - 1U];
        auto const& after = route[step];
        EXPECT_FLOAT_EQ(std::abs(before.x - after.x) + std::abs(before.z - after.z), settings.cell_m);
        EXPECT_LE(std::abs(before.y - after.y), settings.step_m);
        crossed |= before.z > 0 && after.z < 0 && before.y == 0 && after.y < 0;
        if (std::abs(after.z - 1.375F) < .5F) {
            detoured = true;
            EXPECT_GT(std::abs(after.x - .125F), .75F);
        }
    }
    EXPECT_TRUE(crossed);
    EXPECT_TRUE(detoured);
    scene::remove_entity(level, obstructed);
    auto const direct = scene::bake_navigation(level, database, settings).path(start, goal);
    ASSERT_FALSE(direct.empty());
    EXPECT_LT(direct.size(), route.size());

    auto steep_step = settings;
    steep_step.step_m = .05F;
    auto const steep = scene::bake_navigation(level, database, steep_step);
    EXPECT_TRUE(steep.path(start, goal).empty());
    EXPECT_TRUE(scene::NavigationMesh(steep).path(start, goal).empty());
    constexpr XMFLOAT3 low_roof{0, 1.2F, -3};
    box(level, low_roof, {4.5F, .2F, 1.F});
    EXPECT_TRUE(scene::bake_navigation(level, database, settings).path(start, goal).empty());
}

TEST(SceneNavigation, ThinObstaclesAndDisabledSharedCollision) {
    assets::AssetDatabase database;
    scene::SceneDocument  level;
    auto const            floor = collision_mesh(database, "Floor", floor_mesh());
    auto const            wall = collision_mesh(database, "Wall", wall_mesh());
    scene::place_asset(level, database, floor);
    scene::NavigationSettings const settings{.bounds = {{-2, -1, -6}, {2, 3, 0}}, .agent_radius_m = 0};
    constexpr XMFLOAT3              start{-1.125F, -.15F, -3.125F}, goal{1.125F, -.15F, -3.125F};
    auto const                      route = [&] { return scene::bake_navigation(level, database, settings).path(start, goal); };
    ASSERT_FALSE(route().empty());

    auto const thin = box(level, {0, .75F, -3.F}, {.04F, 1.5F, 6.F});
    EXPECT_TRUE(route().empty()) << "A collider between cell centers must still block the crossed footprints.";
    scene::remove_entity(level, thin);

    auto const wall_placement = scene::place_asset(level, database, wall);
    EXPECT_TRUE(route().empty()) << "Vertical mesh walls block navigation even at a cell boundary.";
    level.set<scene::StaticMeshComponent>(wall_placement, {.mesh = wall, .collision_enabled = false});
    EXPECT_FALSE(route().empty());
    level.set<scene::ColliderComponent>(wall_placement, {.kind = scene::ColliderComponent::Kind::Mesh, .mesh = wall});
    EXPECT_TRUE(route().empty()) << "An explicit mesh Collider is independent of the static-mesh collision flag.";
    scene::remove_entity(level, wall_placement);

    scene::place_asset(level, database, wall, {0, 2.F, 0});
    EXPECT_FALSE(route().empty()) << "A vertical surface above the agent leaves the lower floor walkable.";
}

TEST(SceneNavigation, ObstacleOverlayReplansOneAgentWithoutRebaking) {
    using namespace std::chrono_literals;
    assets::AssetDatabase database;
    scene::SceneDocument  level;
    scene::place_asset(level, database, collision_mesh(database, "Floor", floor_mesh()));
    level.navigation = scene::NavigationSettings{.bounds = {{-2, -1, -6}, {2, 3, 0}}};
    auto const                  surface = scene::ensure_navigation(level, database);
    auto const                  key = level.navigation->bake->source_key;
    constexpr XMFLOAT3          start{-1.125F, -.15F, -3.125F}, goal{1.125F, -.15F, -3.125F};
    scene::NavigationMesh const clear(surface);
    ASSERT_EQ(surface.sample_count(), 384U);
    ASSERT_EQ(clear.polygons().size(), 1U);
    EXPECT_EQ(surface.path(start, goal).size(), 10U);
    EXPECT_EQ(clear.path(start, goal).size(), 2U);
    EXPECT_TRUE(clear.path({-3, 0, -3}, goal).empty());
    EXPECT_TRUE(clear.path({0, 3, -3}, goal).empty());
    runtime::NavigationAgent agent(start);
    ASSERT_TRUE(agent.plan(clear, goal));
    agent.advance(100ms, 2.F);
    auto const stopped = agent.position();
    EXPECT_FLOAT_EQ(stopped.x, start.x + .2F);

    std::array obstacles{scene::Bounds{{-.2F, -1, -6}, {.2F, 1, 0}}};
    EXPECT_TRUE(scene::NavigationMesh(surface, obstacles, scene::NavigationBackend::RecastPrototype).path(start, goal).empty());
    scene::NavigationMesh const closed(surface, obstacles);
    EXPECT_FALSE(agent.plan(closed, goal));
    agent.advance(2s, 2.F);
    EXPECT_FLOAT_EQ(agent.position().x, stopped.x);
    EXPECT_FALSE(agent.arrived());
    auto const barrier = box(level, {0, 0, -3}, {.4F, 2, 6});
    EXPECT_TRUE(scene::bake_navigation(level, database, *level.navigation).path(start, goal).empty());
    scene::remove_entity(level, barrier);
    obstacles.front() = {{-.2F, -1, -3.6F}, {.2F, 1, -2.4F}};
    scene::NavigationMesh const prototype(surface, obstacles, scene::NavigationBackend::RecastPrototype);
    runtime::NavigationAgent    prototype_agent(start);
    EXPECT_TRUE(prototype.path({0, 0, -3}, goal).empty());
    ASSERT_TRUE(prototype_agent.plan(prototype, goal));
    prototype_agent.advance(10s, 2.F);
    EXPECT_TRUE(prototype_agent.arrived());
    scene::NavigationMesh const detour(surface, obstacles);
    EXPECT_GT(detour.blocked_samples(), 0U);
    EXPECT_EQ(detour.polygons().size(), 4U);
    EXPECT_TRUE(detour.path({0, 0, -3}, goal).empty());
    ASSERT_TRUE(agent.plan(detour, goal));
    for (unsigned step = 0; step < 300U && !agent.arrived(); ++step) {
        agent.advance(20ms, 2.F);
        auto const point = agent.position();
        EXPECT_TRUE(std::abs(point.x) >= .5F || std::abs(point.z + 3.F) >= .9F);
    }
    EXPECT_TRUE(agent.arrived());
    EXPECT_FLOAT_EQ(agent.position().x, goal.x);
    EXPECT_FLOAT_EQ(agent.position().z, goal.z);
    EXPECT_THROW(agent.advance(-1ms, 1.F), std::invalid_argument);
    obstacles.front() = {{-.2F, 2, -6}, {.2F, 3, 0}};
    EXPECT_EQ(scene::NavigationMesh(surface, obstacles).blocked_samples(), 0U);
    obstacles.front().max.y = 1;
    EXPECT_THROW((void)scene::NavigationMesh(surface, obstacles), std::invalid_argument);
    EXPECT_EQ(level.navigation->bake->source_key, key);
    EXPECT_EQ(surface.path(start, goal).size(), 10U);
}

TEST(SceneNavigation, MovingBoxMatchesFullRebakeWithoutRerasterizingTheFloor) {
    assets::AssetDatabase database;
    scene::SceneDocument  level;
    scene::place_asset(level, database, collision_mesh(database, "Floor", floor_mesh()));
    scene::NavigationSettings const settings{.bounds = {{-2, -1, -6}, {2, 3, 0}}};
    auto const                      floor = scene::bake_navigation(level, database, settings);
    constexpr XMFLOAT3              start{-1.125F, -.15F, -3.125F}, goal{1.125F, -.15F, -3.125F};
    ASSERT_EQ(floor.sample_count(), 384U);
    // The two floor triangles each span all 16 x 24 candidate columns.
    ASSERT_EQ(floor.raster_column_visits(), 768U);
    for (float half_depth : {3.F, .2F}) {
        SCOPED_TRACE(half_depth);
        std::array const            obstacles{scene::Bounds{{-.2F, -1, -3 - half_depth}, {.2F, 1, -3 + half_depth}}};
        scene::NavigationMesh const overlay(floor, obstacles);
        auto const                  id = box(level, {0, 0, -3}, {.4F, 2, 2 * half_depth});
        auto const                  baked = scene::bake_navigation(level, database, settings);
        scene::NavigationMesh const rebuilt(baked);
        scene::remove_entity(level, id);

        // Compare candidate column visits only. Both paths still construct
        // polygons and plan over the same walkable area.
        bool const closed = half_depth == 3.F;
        auto const columns = closed ? 96U : 16U;
        EXPECT_EQ(overlay.obstacle_column_visits(), columns);
        EXPECT_EQ(baked.raster_column_visits(), 768U + columns);
        EXPECT_EQ(overlay.blocked_samples(), columns);
        EXPECT_EQ(baked.sample_count(), floor.sample_count() - columns);
        auto const route = overlay.path(start, goal);
        auto const reference = rebuilt.path(start, goal);
        ASSERT_EQ(route.empty(), closed);
        ASSERT_EQ(route.size(), reference.size());
        for (std::size_t i = 0; i < route.size(); ++i) {
            EXPECT_FLOAT_EQ(route[i].x, reference[i].x);
            EXPECT_FLOAT_EQ(route[i].y, reference[i].y);
            EXPECT_FLOAT_EQ(route[i].z, reference[i].z);
        }
        if (!closed) {
            // Padding extends the blocker to exactly ±0.5 m. The outer
            // cells touching each face must remain traversable on both axes.
            for (float sign : {-1.F, 1.F}) {
                for (auto axis : {XMFLOAT3{sign, 0, 0}, XMFLOAT3{0, 0, sign}}) {
                    for (float distance : {.375F, .625F}) {
                        XMFLOAT3 const probe{axis.x * distance, -.15F, -3 + axis.z * distance};
                        EXPECT_EQ(overlay.path(probe, goal).empty(), distance < .5F);
                        EXPECT_EQ(rebuilt.path(probe, goal).empty(), distance < .5F);
                    }
                }
            }
        }
    }
}

TEST(SceneNavigation, RoundedBoxEdgeLeavesTheAdjacentCellWalkable) {
    assets::AssetDatabase database;
    scene::SceneDocument  level;
    scene::place_asset(level, database, collision_mesh(database, "Floor", floor_mesh()));
    scene::NavigationSettings const settings{.bounds = {{0, -1, -1}, {1, 3, 0}}, .cell_m = .1F, .agent_radius_m = 0};
    auto const                      floor = scene::bake_navigation(level, database, settings);
    std::array const                obstacles{scene::Bounds{{.1F, -1, -1}, {.3F, 1, 0}}};
    scene::NavigationMesh const     overlay(floor, obstacles);
    box(level, {.2F, 0, -.5F}, {.2F, 2, 1});
    auto const baked = scene::bake_navigation(level, database, settings);
    EXPECT_EQ(overlay.blocked_samples(), 20U);
    EXPECT_EQ(baked.sample_count(), 80U);
    constexpr XMFLOAT3 start{.35F, -.15F, -.55F}, goal{.85F, -.15F, -.55F};
    EXPECT_FALSE(overlay.path(start, goal).empty());
    EXPECT_FALSE(scene::NavigationMesh(baked).path(start, goal).empty());
}

TEST(SceneNavigation, AuthoredExclusionRoundTripAndRebake) {
    assets::AssetDatabase database;
    auto                  level = scene::create_default_scene();
    auto const            floor = collision_mesh(database, "Floor", floor_mesh());
    scene::place_asset(level, database, floor);
    level.navigation = scene::NavigationSettings{.bounds = {{-2, -1, -6}, {2, 3, 0}}, .agent_radius_m = 0};
    constexpr XMFLOAT3 start{-1.125F, -.15F, -3.125F}, goal{1.125F, -.15F, -3.125F};
    ASSERT_FALSE(scene::bake_navigation(level, database, *level.navigation).path(start, goal).empty());
    level.navigation->exclusions.push_back({{-.2F, -1.F, -6.F}, {.2F, 1.F, 0.F}});
    EXPECT_TRUE(scene::ensure_navigation(level, database).path(start, goal).empty());
    ASSERT_TRUE(level.navigation->bake.has_value());
    auto const old_key = level.navigation->bake->source_key;
    auto const encoded = tajs::test::scene_bytes(assets::new_asset_id(), "Navigation", level);
    auto       restored = tajs::test::scene_from_bytes(encoded);
    ASSERT_TRUE(restored.navigation.has_value());
    ASSERT_EQ(restored.navigation->exclusions.size(), 1U);
    ASSERT_TRUE(restored.navigation->bake.has_value());
    EXPECT_TRUE(scene::ensure_navigation(restored, database).path(start, goal).empty());
    EXPECT_EQ(restored.navigation->bake->source_key, old_key);
    restored.navigation->exclusions.clear();
    EXPECT_FALSE(scene::ensure_navigation(restored, database).path(start, goal).empty());
    EXPECT_NE(restored.navigation->bake->source_key, old_key);
    auto const obstacle = box(restored, {0, .75F, -3.F}, {.2F, 1.5F, 6.F});
    EXPECT_TRUE(scene::ensure_navigation(restored, database).path(start, goal).empty());
    auto const layer = scene::create_entity(restored, database, scene::EntityTemplate::DataLayer, {});
    ASSERT_TRUE(scene::assign_data_layer(restored, obstacle, layer));
    ASSERT_TRUE(scene::set_layer_active(restored, layer, false));
    EXPECT_FALSE(scene::current_navigation(restored, database));
    EXPECT_FALSE(scene::ensure_navigation(restored, database).path(start, goal).empty());
    ASSERT_TRUE(scene::set_layer_active(restored, layer, true));
    EXPECT_TRUE(scene::ensure_navigation(restored, database).path(start, goal).empty());
    scene::remove_entity(restored, obstacle);
    EXPECT_FALSE(scene::ensure_navigation(restored, database).path(start, goal).empty());
    auto const floor_key = restored.navigation->bake->source_key;
    database.replace(floor, assets::StaticMeshAsset{.primitives = {{.mesh = wall_mesh()}},
                                                    .slots = {{.name = "Surface", .material = {}}},
                                                    .collision = assets::SharedCollision::MeshTriangles});
    EXPECT_TRUE(scene::ensure_navigation(restored, database).path(start, goal).empty());
    EXPECT_NE(restored.navigation->bake->source_key, floor_key);
}
