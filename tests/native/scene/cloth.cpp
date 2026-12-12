#include "engine/assets/animation_asset.h"
#include "engine/project/project_authoring_session.h"
#include "engine/renderer/visibility/visibility_geometry.h"
#include "engine/runtime/play_session.h"
#include "engine/scene/authoring.h"
#include "engine/scene/cloth.h"
#include "tests/support/environment.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <memory>
#include <stdexcept>

namespace {
using namespace tajs;
using namespace tajs::scene;
using namespace std::chrono_literals;

TEST(SceneCloth, WindAdvancesOnlyOnFixedTicksAndKeepsTheSeamPinned) {
    SceneDocument         level;
    assets::AssetDatabase database;
    auto const            id = create_entity(level, database, EntityTemplate::ClothPanel, {10, 4, -2});
    runtime::PlaySession  fixed(level, database);
    runtime::PlaySession  grouped(level, database);
    ASSERT_EQ(fixed.world().sections.size(), 1U);
    auto const rest = fixed.world().sections.front().mesh;
    ASSERT_EQ(rest->vertices.size(), 81U);
    ASSERT_EQ(rest->indices.size(), 384U);
    EXPECT_FLOAT_EQ(rest->vertices.front().position.y, 1.F);
    EXPECT_FLOAT_EQ(rest->vertices.front().normal.z, 1.F);
    auto const revision = fixed.scene_revision();
    fixed.advance(19ms);
    EXPECT_EQ(fixed.scene_revision(), revision);
    fixed.advance(1ms);
    EXPECT_GT(fixed.scene_revision(), revision);
    auto const first = fixed.world().sections.front().mesh;
    EXPECT_EQ(first->previous_pose_source.lock(), rest);
    ASSERT_EQ(first->previous_positions.size(), cloth_vertices);
    EXPECT_FLOAT_EQ(first->previous_positions.back().z, 0.F);
    // Measure the actual visibility payload with and without motion history.
    // This excludes allocation padding and any ray acceleration structure.
    EXPECT_EQ(renderer::PackedVisibilityGeometry(std::array{rest}).bytes().size(), 7392U);
    EXPECT_EQ(renderer::PackedVisibilityGeometry(std::array{first}).bytes().size(), 8364U);
    for (unsigned tick = 1; tick < 25; ++tick) {
        fixed.advance(20ms);
    }
    for (unsigned frame = 0; frame < 5; ++frame) {
        grouped.advance(100ms);
    }
    auto const& section = fixed.world().sections.front();
    EXPECT_EQ(section.id, id);
    EXPECT_FLOAT_EQ(section.transform._41, 10.F);
    EXPECT_FLOAT_EQ(section.transform._42, 4.F);
    EXPECT_GT(section.bounds.max.z, -1.95F);
    auto const& comparison = grouped.world().sections.front().mesh->vertices;
    for (unsigned i = 0; i < cloth_vertices; ++i) {
        auto const& vertex = section.mesh->vertices[i];
        auto const& expected = i < cloth_side ? rest->vertices[i] : comparison[i];
        EXPECT_EQ(vertex.position.x, expected.position.x);
        EXPECT_EQ(vertex.position.y, expected.position.y);
        EXPECT_EQ(vertex.position.z, expected.position.z);
    }
    auto const scene_id = assets::new_asset_id();
    auto       restored = runtime::PlaySession::restore_state(fixed.save_state(scene_id), scene_id, level, database);
    EXPECT_FLOAT_EQ(restored->world().sections.front().mesh->vertices.back().position.z, 0.F);
    EXPECT_FLOAT_EQ(extract_render_world(level).sections.front().mesh->vertices.back().position.z, 0.F);
}

TEST(SceneCloth, AnimatedParentHidesEffectsWithoutRestartingSimulation) {
    SceneDocument             level;
    assets::AssetDatabase     database;
    assets::AnimationSetAsset source;
    source.nodes.resize(1);
    source.clips.push_back({.name = "Reveal",
                            .key = "Reveal",
                            .duration_seconds = .15F,
                            .tracks = {{.property = "visibility",
                                        .interpolation = assets::AnimationInterpolation::Step,
                                        .components = 1,
                                        .times = {0, .03F, .09F, .15F},
                                        .values = {0, 1, 0, 1}}}});
    auto const animation = database.create("Reveal", source);
    auto const player =
        level.insert({.name = "Player", .components = {.animation_player = AnimationPlayerComponent{.source = animation, .loop = false}}});
    auto const parent = level.insert({.name = "Animated", .parent = player, .components = {.animation_node = AnimationNodeComponent{}}});
    auto const panel = level.insert({.name = "Panel", .parent = parent, .components = {.cloth_panel = ClothPanelComponent{}}});
    auto const emitter = level.insert(
        {.name = "Emitter", .parent = parent, .components = {.particle_emitter = ParticleEmitterComponent{.rate = 20, .prewarm = false}}});
    for (bool visible : {false, true}) {
        level.set<VisibilityComponent>(parent, {visible});
        runtime::PlaySession play(level, database);
        EXPECT_TRUE(play.world().sections.empty());
        play.advance(20ms);
        EXPECT_TRUE(play.world().sections.empty());
        play.advance(40ms);
        auto const& sections = play.world().sections;
        EXPECT_EQ(std::ranges::count(sections, emitter, &EvaluatedStaticMeshSection::id), 2);
        auto const first = std::ranges::find(sections, panel, &EvaluatedStaticMeshSection::id);
        ASSERT_NE(first, sections.end());
        auto const displacement = first->mesh->vertices.back().position.z;
        EXPECT_GT(displacement, 0.F);
        play.advance(40ms);
        EXPECT_TRUE(play.world().sections.empty());
        play.advance(60ms);
        auto const& resumed = play.world().sections;
        EXPECT_EQ(std::ranges::count(resumed, emitter, &EvaluatedStaticMeshSection::id), 4);
        auto const last = std::ranges::find(resumed, panel, &EvaluatedStaticMeshSection::id);
        ASSERT_NE(last, resumed.end());
        EXPECT_GT(last->mesh->vertices.back().position.z, displacement);
        EXPECT_FALSE(last->mesh->previous_pose_valid);
        EXPECT_EQ(level.get<VisibilityComponent>(parent).visible, visible);
    }
}

TEST(SceneCloth, GravityAndStrongWindStayBoundedOverRepeatedSteps) {
    SceneDocument         level;
    assets::AssetDatabase database;
    auto const            still = create_entity(level, database, EntityTemplate::ClothPanel, {});
    auto const            windy = create_entity(level, database, EntityTemplate::ClothPanel, {5, 0, 0});
    ASSERT_TRUE(apply_property_edit(level, {still, "cloth.wind_mps2", "0"}));
    ASSERT_TRUE(apply_property_edit(level, {windy, "cloth.wind_mps2", "-20"}));
    physics::PhysicsWorld world(level, database);
    float                 stretch = 0.F;
    bool                  moved = false;
    for (unsigned tick = 0; tick < 500; ++tick) {
        world.step(.02F);
        auto const poses = world.cloth_poses();
        ASSERT_EQ(poses.size(), 2U);
        EXPECT_NEAR(poses.front().offsets.back().z, 0.F, 1.e-5F);
        moved |= poses.back().offsets.back().z < -.25F;
        for (auto const& pose : poses) {
            for (unsigned i = 0; i < cloth_vertices; ++i) {
                auto const p = pose.offsets[i];
                ASSERT_TRUE(std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z));
                if (i < cloth_side) {
                    ASSERT_FLOAT_EQ(p.y, 1.F);
                    ASSERT_FLOAT_EQ(p.z, 0.F);
                }
                auto const check_edge = [&](unsigned other) {
                    auto const  q = pose.offsets[other];
                    float const length = std::hypot(p.x - q.x, p.y - q.y, p.z - q.z);
                    stretch = std::max(stretch, std::abs(length / .25F - 1.F));
                };
                if (i >= cloth_side) {
                    check_edge(i - cloth_side);
                }
                if (i % cloth_side) {
                    check_edge(i - 1);
                }
            }
        }
    }
    EXPECT_TRUE(moved);
    EXPECT_LT(stretch, .08F);
    // Under constant acceleration the settled sheet should align with the
    // resultant of wind and gravity, measured from the pinned seam.
    auto const hem = world.cloth_poses().back().offsets[cloth_vertices - 1 - cloth_side / 2];
    auto const magnitude = std::hypot(20.F, 9.81F);
    EXPECT_NEAR(hem.z, -2.F * 20.F / magnitude, .15F);
    EXPECT_NEAR(hem.y, 1.F - 2.F * 9.81F / magnitude, .15F);
}

TEST(SceneCloth, AuthoringRoundTripAndVisiblePanelLimit) {
    test::TestDirectory directory;
    auto const          path = std::filesystem::absolute(directory.path()) / "Fabric" / "Fabric.tproject";
    create_native_project(path, "Fabric");
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(path));
    auto const scene_id = session.open_scene(session.project()->startup_scene());
    auto       level = *session.find_scene(scene_id)->document;
    auto       database = std::make_shared<assets::AssetDatabase>(*session.database());
    auto const entity = create_entity(level, *database, EntityTemplate::ClothPanel, {1, 2, 3});
    ASSERT_TRUE(apply_property_edit(level, {entity, "cloth.width_m", "150 cm"}));
    ASSERT_TRUE(apply_property_edit(level, {entity, "cloth.height_m", "1 m"}));
    ASSERT_TRUE(apply_property_edit(level, {entity, "cloth.wind_mps2", "-4"}));
    EXPECT_THROW(apply_property_edit(level, {entity, "cloth.width_m", "0"}), std::invalid_argument);
    EXPECT_THROW(apply_property_edit(level, {entity, "cloth.wind_mps2", "1000"}), std::invalid_argument);
    EXPECT_FLOAT_EQ(level.get<ClothPanelComponent>(entity).width_m, 1.5F);
    session.commit({.scene = scene_id, .document = level, .database = std::move(database)});
    session.save_all();
    auto restored = open_scene(path);
    EXPECT_EQ(restored.document.get<ClothPanelComponent>(entity), level.get<ClothPanelComponent>(entity));
    auto const layer = create_entity(level, restored.assets, EntityTemplate::DataLayer, {});
    ASSERT_TRUE(assign_data_layer(level, entity, layer));
    auto const hidden = create_entity(level, restored.assets, EntityTemplate::ClothPanel, {});
    level.set<VisibilityComponent>(hidden, {false});
    EntityId last = 0;
    for (std::size_t i = 0; i < cloth_panel_limit; ++i) {
        last = create_entity(level, restored.assets, EntityTemplate::ClothPanel, {});
    }
    auto const full = extract_render_world(level, restored.assets);
    EXPECT_FALSE(std::ranges::contains(full.sections, last, &EvaluatedStaticMeshSection::id));
    ASSERT_TRUE(set_layer_active(level, layer, false));
    runtime::PlaySession play(level, restored.assets);
    auto const           poses = play.enable_physics().cloth_poses();
    ASSERT_EQ(poses.size(), cloth_panel_limit);
    EXPECT_EQ(poses.back().entity, last);
    EXPECT_FALSE(std::ranges::contains(play.world().sections, entity, &EvaluatedStaticMeshSection::id));
    EXPECT_TRUE(std::ranges::contains(play.world().sections, last, &EvaluatedStaticMeshSection::id));
}
} // namespace
