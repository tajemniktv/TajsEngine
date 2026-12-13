#include "engine/project/project_authoring_session.h"
#include "engine/runtime/play_session.h"
#include "engine/scene/authoring.h"
#include "engine/scene/particles.h"
#include "tests/support/environment.h"

#include <algorithm>
#include <chrono>
#include <limits>
#include <stdexcept>

namespace {
using namespace tajs;
using namespace tajs::scene;
using namespace std::chrono_literals;

TEST(SceneParticles, ExactBirthRetirementAndSeededTrajectory) {
    ParticleEmitterComponent emitter;
    emitter.rate = 4;
    emitter.prewarm = false;
    emitter.lifetime_s = 0.5F;
    emitter.wind_x_mps = 2;
    emitter.rise_mps = 1;
    emitter.gravity_mps2 = 4;
    emitter.scatter_mps = 0;
    auto const sample = [&](std::chrono::nanoseconds elapsed) {
        return evaluate_particles(7, emitter, DirectX::XMMatrixTranslation(0, 3, 0), elapsed);
    };
    auto const first = sample(0ns);
    ASSERT_EQ(first.size(), 1U);
    EXPECT_EQ(sample(250ms - 1ns).size(), 1U);
    auto const next = sample(250ms);
    ASSERT_EQ(next.size(), 2U);
    EXPECT_EQ(next.back().primitive, first.front().primitive);
    EXPECT_EQ(next.back().mesh, first.front().mesh);
    EXPECT_EQ(next.back().mesh->indices.size(), 24U);
    EXPECT_FALSE(next.back().casts_shadows);
    EXPECT_FLOAT_EQ(next.back().transform._41, first.front().transform._41 + 0.5F);
    EXPECT_FLOAT_EQ(next.back().transform._42, 3.125F);
    auto const retired = sample(500ms);
    ASSERT_EQ(retired.size(), 2U);
    EXPECT_FALSE(std::ranges::contains(retired, first.front().primitive, &EvaluatedStaticMeshSection::primitive));
    EXPECT_EQ(sample(0ns).front().transform._41, first.front().transform._41);
    ++emitter.seed;
    EXPECT_NE(sample(0ns).front().transform._41, first.front().transform._41);
    EXPECT_THROW(sample(-1ns), std::invalid_argument);
    emitter.radius_m = std::numeric_limits<float>::quiet_NaN();
    EXPECT_THROW(sample(0ns), std::invalid_argument);
}

TEST(SceneParticles, BudgetIsStableAcrossSparseStorageAndLayerChanges) {
    SceneDocument            level;
    assets::AssetDatabase    database;
    auto const               layer = create_entity(level, database, EntityTemplate::DataLayer, {});
    EntityId                 first = 0;
    EntityId                 last = 0;
    ParticleEmitterComponent emitter;
    emitter.rate = 512;
    emitter.lifetime_s = 10;
    for (std::size_t i = 0; i <= particle_world_limit / particle_emitter_limit; ++i) {
        last = create_entity(level, database, EntityTemplate::ParticleEmitter, {});
        level.set(last, emitter);
        if (!i) {
            first = last;
        }
    }
    ASSERT_TRUE(level.remove<ParticleEmitterComponent>(first));
    level.set(first, emitter);
    ASSERT_TRUE(assign_data_layer(level, first, layer));
    auto const full = extract_render_world(level);
    EXPECT_EQ(full.sections.size(), particle_world_limit);
    EXPECT_EQ(std::ranges::count(full.sections, first, &EvaluatedStaticMeshSection::id),
              static_cast<std::ptrdiff_t>(particle_emitter_limit));
    EXPECT_FALSE(std::ranges::contains(full.sections, last, &EvaluatedStaticMeshSection::id));
    ASSERT_TRUE(set_layer_active(level, layer, false));
    auto const hidden = extract_render_world(level);
    EXPECT_EQ(hidden.sections.size(), particle_world_limit);
    EXPECT_FALSE(std::ranges::contains(hidden.sections, first, &EvaluatedStaticMeshSection::id));
    EXPECT_TRUE(std::ranges::contains(hidden.sections, last, &EvaluatedStaticMeshSection::id));
}

TEST(SceneParticles, NativeRoundTripAndFixedPlayClock) {
    test::TestDirectory directory;
    auto const          path = std::filesystem::absolute(directory.path()) / "Snow" / "Snow.tproject";
    create_native_project(path, "Snow");
    ProjectAuthoringSession session;
    session.reset(std::make_unique<NativeProject>(path));
    auto const scene_id = session.open_scene(session.project()->startup_scene());
    auto       level = *session.find_scene(scene_id)->document;
    auto       database = std::make_shared<assets::AssetDatabase>(*session.database());
    auto const entity = create_entity(level, *database, EntityTemplate::ParticleEmitter, {0, 2, 0});
    ASSERT_TRUE(apply_property_edit(level, {entity, "particles.seed", "713"}));
    ASSERT_TRUE(apply_property_edit(level, {entity, "particles.radius_m", "2 cm"}));
    ASSERT_TRUE(apply_property_edit(level, {entity, "particles.rate", "20"}));
    ASSERT_TRUE(apply_property_edit(level, {entity, "particles.prewarm", "false"}));
    EXPECT_THROW(apply_property_edit(level, {entity, "particles.rate", "2.5"}), std::invalid_argument);
    EXPECT_THROW(apply_property_edit(level, {entity, "particles.lifetime_s", "0"}), std::invalid_argument);
    EXPECT_FLOAT_EQ(level.get<ParticleEmitterComponent>(entity).radius_m, 0.02F);
    session.commit({.scene = scene_id, .document = level, .database = std::move(database)});
    session.save_all();
    auto restored = open_scene(path);
    EXPECT_EQ(restored.document.get<ParticleEmitterComponent>(entity), level.get<ParticleEmitterComponent>(entity));
    runtime::PlaySession fixed(restored.document, restored.assets);
    runtime::PlaySession variable(restored.document, restored.assets);
    auto const           revision = fixed.scene_revision();
    fixed.advance(19ms);
    EXPECT_EQ(fixed.scene_revision(), revision);
    fixed.advance(81ms);
    for (int i = 0; i < 5; ++i) {
        variable.advance(20ms);
    }
    EXPECT_GT(fixed.scene_revision(), revision);
    auto const get = [entity](RenderWorldSnapshot const& world) {
        std::vector<std::array<float, 3>> positions;
        for (auto const& section : world.sections) {
            if (section.id == entity) {
                positions.push_back({section.transform._41, section.transform._42, section.transform._43});
            }
        }
        return positions;
    };
    EXPECT_EQ(get(fixed.world()).size(), 3U);
    EXPECT_EQ(get(fixed.world()), get(variable.world()));
    EXPECT_EQ(get(extract_render_world(restored.document, restored.assets)).size(), 1U);
}
TEST(SceneParticles, CompactLayerPublicationMatchesExactSections) {
    SceneDocument         level;
    assets::AssetDatabase database;
    auto const            layer = create_entity(level, database, EntityTemplate::DataLayer, {});
    auto const            owner = create_entity(level, database, EntityTemplate::ParticleEmitter, {2, 1, -3});
    level.set(owner, ParticleEmitterComponent{.seed = 713U, .rate = 16U, .prewarm = false, .lifetime_s = 1.F});
    ASSERT_TRUE(assign_data_layer(level, owner, layer));
    auto compact = [&](auto time) {
        return extract_render_world(level, database, nullptr, nullptr, nullptr, {}, time, {}, ParticleExtraction::Compact);
    };
    auto initial = compact(0ns);
    ASSERT_TRUE(initial.particle_batch);
    EXPECT_EQ(initial.particle_batch->count, 1U);
    EXPECT_TRUE(initial.sections.empty());
    auto next = compact(1250ms);
    ASSERT_TRUE(next.particle_batch);
    EXPECT_EQ(next.particle_batch->count, 16U);
    auto const control = extract_render_world(level, database, nullptr, nullptr, nullptr, {}, 1250ms);
    auto const bounds = next.bounds;
    materialize_particles(next);
    ASSERT_FALSE(next.particle_batch);
    ASSERT_EQ(next.sections.size(), control.sections.size());
    for (unsigned index = 0; index < next.sections.size(); ++index) {
        auto const& row = next.sections[index];
        EXPECT_EQ(row.id, owner);
        EXPECT_EQ(row.primitive, control.sections[index].primitive);
        EXPECT_NE(row.primitive, initial.particle_batch->primitive(0));
        EXPECT_EQ(row.transform._41, control.sections[index].transform._41);
        EXPECT_EQ(row.transform._42, control.sections[index].transform._42);
        EXPECT_EQ(row.transform._43, control.sections[index].transform._43);
        EXPECT_TRUE(row.bounds.min.x >= bounds.min.x && row.bounds.min.y >= bounds.min.y && row.bounds.min.z >= bounds.min.z);
        EXPECT_TRUE(row.bounds.max.x <= bounds.max.x && row.bounds.max.y <= bounds.max.y && row.bounds.max.z <= bounds.max.z);
    }
    ASSERT_TRUE(set_layer_active(level, layer, false));
    auto hidden = compact(1250ms);
    EXPECT_FALSE(hidden.particle_batch);
    EXPECT_TRUE(hidden.sections.empty());
    ASSERT_TRUE(set_layer_active(level, layer, true));
    EXPECT_TRUE(compact(1250ms).particle_batch);
}
} // namespace
