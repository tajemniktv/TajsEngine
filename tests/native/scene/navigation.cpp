#include "tests/support/environment.h"
#include "engine/assets/asset_database.h"
#include "engine/assets/terrain.h"
#include "engine/scene/authoring.h"
#include "engine/scene/navigation.h"

#include <algorithm>
#include <cmath>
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

scene::EntityId box(scene::LevelDocument& level, XMFLOAT3 center, XMFLOAT3 size) {
    auto entity = scene::EntityRecord{.name = "Navigation obstruction", .position = center};
    entity.components.collider = scene::ColliderComponent{.dimensions_m = size};
    return level.insert(std::move(entity));
}
} // namespace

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
    auto       level = scene::create_default_level();
    scene::place_asset(level, database, terrain_id);
    constexpr scene::NavigationSettings settings{.bounds = {{-4, -1, -6}, {4, 3, 4}}};
    constexpr XMFLOAT3                  start{.125F, 0, 3.625F}, goal{.125F, -.15F, -5.625F};
    auto const                          cut = scene::bake_navigation(level, database, settings);
    EXPECT_EQ(cut.sample_count(), 512U);
    EXPECT_TRUE(cut.path(start, goal).empty());
    EXPECT_TRUE(cut.path(start, {.125F, 0.F, -1.125F}).empty());

    scene::place_asset(level, database, floor_id);
    auto const obstructed = box(level, {.125F, .75F, 1.375F}, {1.F, 1.5F, .75F});
    auto const connected = scene::bake_navigation(level, database, settings);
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
    EXPECT_LT(scene::bake_navigation(level, database, settings).path(start, goal).size(), route.size());

    auto steep_step = settings;
    steep_step.step_m = .05F;
    EXPECT_TRUE(scene::bake_navigation(level, database, steep_step).path(start, goal).empty());
    constexpr XMFLOAT3 low_roof{0, 1.2F, -3};
    box(level, low_roof, {4.5F, .2F, 1.F});
    EXPECT_TRUE(scene::bake_navigation(level, database, settings).path(start, goal).empty());
}
