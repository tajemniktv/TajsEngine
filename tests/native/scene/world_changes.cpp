#include "tests/support/environment.h"
#include "engine/scene/authoring.h"
#include "engine/assets/engine_content.h"
#include "engine/scene/world_changes.h"
#include <limits>

#include <chrono>
#include <iostream>

namespace {
using namespace tajs;
TEST(SceneWorldChanges, StableLayoutCandidatesPreserveMotionAndShadowFootprints) {
    using namespace scene;
    std::vector<EvaluatedStaticMeshSection> original(200);
    original[12].id = 17;
    original[181].id = 31;
    auto next = original;
    next[12].transform._41 = 4.F;
    next[12].bounds.min.x = next[12].bounds.max.x = 4.F;
    next[181].material.alpha_cutoff = .5F;
    std::array const indices{12U, 95U, 181U};
    auto const       changes = compare_world_sections(original, next, std::span(indices));
    auto const       full = compare_world_sections(original, next);
    ASSERT_EQ(changes.count, 4U);
    ASSERT_EQ(changes.count, full.count);
    EXPECT_TRUE(changes.geometry && changes.casters);
    EXPECT_FALSE(changes.membership || changes.unknown_bounds);
    for (std::size_t i = 0; i < changes.count; ++i) {
        EXPECT_EQ(changes.footprints[i].entity, full.footprints[i].entity);
        EXPECT_EQ(changes.footprints[i].previous, full.footprints[i].previous);
        EXPECT_EQ(changes.footprints[i].bounds.min.x, full.footprints[i].bounds.min.x);
    }
    next.pop_back();
    EXPECT_TRUE(compare_world_sections(original, next, std::span(indices)).membership);
}

TEST(SceneWorldChanges, ReceiverExpansionPreservesOnlyUnchangedOrderedCasters) {
    using namespace scene;
    std::vector<EvaluatedStaticMeshSection> original(2);
    original[0].id = 17;
    original[1].id = 31;
    auto expanded = original;
    auto page = original.front();
    page.readers = {.camera = true, .caster = false, .rays = false};
    ASSERT_TRUE(page.casts_shadows);
    expanded.insert(expanded.begin() + 1, WorldChanges::capacity + 1, page);
    for (unsigned i = 1; i + 1 < expanded.size(); ++i)
        expanded[i].mesh_page = i;
    auto const changes = compare_world_sections(original, expanded);
    EXPECT_TRUE(changes.geometry && changes.membership && changes.unknown_bounds);
    EXPECT_FALSE(changes.casters);
    EXPECT_FALSE(compare_world_sections(expanded, original).casters);
    expanded.back().material.alpha_cutoff = .5F;
    EXPECT_TRUE(compare_world_sections(original, expanded).casters);
    expanded.back() = original.back();
    std::swap(expanded.front(), expanded.back());
    EXPECT_TRUE(compare_world_sections(original, expanded).casters);
    std::swap(expanded.front(), expanded.back());
    expanded.push_back(original.back());
    EXPECT_TRUE(compare_world_sections(original, expanded).casters);
}

TEST(SceneWorldChanges, SparseEditExtraction) {
    using Clock = std::chrono::steady_clock;
    auto                  document = scene::create_default_scene({});
    assets::AssetDatabase catalog;
    auto const            mesh = assets::engine_primitive_id(assets::PrimitiveKind::Box);
    scene::EntityId       target = 0;
    for (unsigned i = 0; i < 256; ++i) {
        target = scene::place_mesh(document, mesh, "Box", {static_cast<float>(i) * 2, 0, 0});
    }
    auto before = scene::extract_render_world(document, catalog);
    ASSERT_EQ(before.sections.size(), 256U);
    scene::apply_property_edit(document, {target, "transform.position.y", "75 cm"});
    auto const begin = Clock::now();
    auto       after = scene::extract_render_world(document, catalog);
    auto const elapsed = Clock::now() - begin;
    ASSERT_EQ(after.sections.size(), before.sections.size());
    EXPECT_NE(after.sections.back().transform._42, before.sections.back().transform._42);
    scene::WorldChangeHistory history;
    auto const                cursor = history.current();
    auto const                diff_begin = Clock::now();
    auto const                changes = scene::compare_world_sections(before.sections, after.sections);
    history.publish(changes);
    auto const touched = history.since(cursor, scene::ChangeConsumer::ShadowCasters);
    auto const diff_elapsed = Clock::now() - diff_begin;
    ASSERT_FALSE(touched.full);
    ASSERT_EQ(touched.count, 2U);
    EXPECT_EQ(changes.footprints[0].entity, target);
    EXPECT_TRUE(changes.geometry);
    EXPECT_FALSE(changes.membership);
    std::cout << "Journal diff + publish + read ns " << std::chrono::duration_cast<std::chrono::nanoseconds>(diff_elapsed).count()
              << ", retained bytes " << history.retained_bytes() << ", changed footprints " << touched.count << '\n';
    std::cout << "Full extraction for 1 of 256 edits (ns): " << std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count()
              << ", section storage bytes " << after.sections.size() * sizeof(scene::EvaluatedStaticMeshSection) << '\n';
}
TEST(SceneWorldChanges, SurfaceIdentityAndEffectiveBoundaryCoverage) {
    using namespace scene;
    std::array<EvaluatedStaticMeshSection, 1> source{};
    source[0].mesh = std::make_shared<assets::MeshAsset>();
    source[0].id = 41;
    source[0].primitive = 2;
    source[0].mesh_page = 1;
    source[0].foliage_owner = 19;
    source[0].bounds = {{0, 0, 0}, {1, 1, 1}};
    auto const expect_replacement = [&](auto member) {
        auto next = source;
        ++(next[0].*member);
        EXPECT_NE(source[0].surface_key(), next[0].surface_key());
        auto const delta = compare_world_sections(source, next);
        EXPECT_TRUE(delta.membership);
        EXPECT_TRUE(delta.geometry);
        EXPECT_TRUE(delta.casters);
    };
    expect_replacement(&EvaluatedStaticMeshSection::id);
    expect_replacement(&EvaluatedStaticMeshSection::primitive);
    expect_replacement(&EvaluatedStaticMeshSection::mesh_page);
    expect_replacement(&EvaluatedStaticMeshSection::foliage_owner);

    auto boundary = source;
    boundary[0].material.null_interface = true;
    auto const removed = compare_world_sections(source, boundary);
    EXPECT_TRUE(removed.casters);
    EXPECT_FALSE(removed.geometry);
    EXPECT_EQ(removed.count, 2U);
    EXPECT_TRUE(compare_world_sections(boundary, source).casters);
    auto fiber = boundary;
    fiber[0].material.hair = true;
    EXPECT_TRUE(compare_world_sections(boundary, fiber).casters);
    EXPECT_FALSE(compare_world_sections(source, fiber).casters);
    fiber[0].material.null_interface = false;
    EXPECT_FALSE(compare_world_sections(source, fiber).casters);
}

TEST(SceneWorldChanges, ReadersCatchUpIndependentlyAndExpireWithoutRetainingSnapshots) {
    using namespace scene;
    WorldChangeHistory                        history;
    std::array<EvaluatedStaticMeshSection, 1> sections{};
    sections[0].id = 32;
    sections[0].bounds = {{0, 0, 0}, {1, 1, 1}};
    history.publish(compare_world_sections({}, sections));
    auto const initial = history.current();
    history.publish(compare_world_sections(sections, sections));
    EXPECT_EQ(history.current(), initial);
    auto fast = initial;
    for (unsigned i = 1; i <= WorldChangeHistory::depth; ++i) {
        auto moved = sections;
        moved[0].bounds.min.x += 1;
        moved[0].bounds.max.x += 1;
        moved[0].transform._41 += 1;
        auto delta = compare_world_sections(sections, moved);
        delta.include_shadow_reach(false, 3.F);
        history.publish(delta);
        auto const dirty = history.since(fast, ChangeConsumer::ShadowCasters);
        ASSERT_FALSE(dirty.full);
        ASSERT_EQ(dirty.count, 2U);
        EXPECT_FLOAT_EQ(dirty.bounds()[0].min.x, static_cast<float>(i - 1));
        EXPECT_FLOAT_EQ(dirty.bounds()[1].min.x, static_cast<float>(i));
        fast = dirty.through;
        sections = moved;
    }
    auto const slow = history.since(initial, ChangeConsumer::Probes);
    ASSERT_FALSE(slow.full);
    ASSERT_EQ(slow.count, WorldChangeHistory::depth * 2);
    EXPECT_FLOAT_EQ(slow.shadow_range, 3.F);
    EXPECT_FLOAT_EQ(slow.bounds().front().min.x, 0.F);
    EXPECT_FLOAT_EQ(slow.bounds().back().min.x, static_cast<float>(WorldChangeHistory::depth));
    EXPECT_FALSE(history.lookup(initial));
    auto removed = compare_world_sections(sections, {});
    ASSERT_TRUE(removed.membership);
    ASSERT_EQ(removed.count, 1U);
    EXPECT_TRUE(removed.footprints[0].previous);
    history.publish(removed);
    EXPECT_TRUE(history.since(initial, ChangeConsumer::Probes).full);
    EXPECT_TRUE(history.since(initial, ChangeConsumer::ShadowCasters).full);
    EXPECT_EQ(history.since(fast, ChangeConsumer::ShadowCasters).count, 1U);
    WorldChangeHistory reload(initial.world);
    reload.publish(removed);
    EXPECT_NE(initial.generation, reload.current().generation);
    EXPECT_TRUE(reload.since(initial, ChangeConsumer::Probes).full);
    EXPECT_FALSE(reload.lookup(initial));
    EXPECT_TRUE(history.since({}, ChangeConsumer::ShadowCasters).full);
}

TEST(SceneWorldChanges, RowReusePoseAndUnknownInfluence) {
    using namespace scene;
    WorldChangeHistory                        history;
    std::array<EvaluatedStaticMeshSection, 2> rows{};
    rows[0].id = 8;
    rows[1].id = 3;
    rows[1].casts_shadows = false;
    rows[0].bounds = {{0, 0, 0}, {1, 1, 1}};
    rows[1].bounds = {{3, 0, 0}, {4, 1, 1}};
    history.publish(compare_world_sections({}, rows));
    auto cursor = history.current();
    auto next = rows;
    next[0].id = 91;
    next[1].primitive = 42;
    auto delta = compare_world_sections(rows, next);
    delta.include_shadow_reach(true, 1.F);
    history.publish(delta);
    auto saved = history.lookup(history.current());
    ASSERT_TRUE(saved);
    ASSERT_EQ(saved->count, 4U);
    EXPECT_TRUE(saved->membership);
    EXPECT_EQ(saved->footprints[0].entity, 8U);
    EXPECT_EQ(saved->footprints[1].entity, 91U);
    EXPECT_EQ(saved->footprints[2].entity, 3U);
    EXPECT_EQ(saved->footprints[3].primitive, 42U);
    EXPECT_TRUE(history.since(cursor, ChangeConsumer::Probes).full);
    EXPECT_EQ(history.since(cursor, ChangeConsumer::ShadowCasters).count, 2U);
    cursor = history.current();
    next = rows;
    next[0].mesh = std::make_shared<assets::MeshAsset>();
    auto const pose = compare_world_sections(rows, next);
    EXPECT_TRUE(pose.mesh_or_pose);
    EXPECT_FALSE(pose.membership);
    history.publish(pose);
    EXPECT_EQ(history.since(cursor, ChangeConsumer::Probes).count, 2U);
    auto const weak = std::weak_ptr(next[0].mesh);
    next[0].mesh.reset();
    EXPECT_TRUE(weak.expired());
    cursor = history.current();
    next[0].bounds.min.x = std::numeric_limits<float>::quiet_NaN();
    history.publish(compare_world_sections(rows, next));
    EXPECT_TRUE(history.since(cursor, ChangeConsumer::ShadowCasters).full);
    EXPECT_TRUE(history.since(cursor, ChangeConsumer::Probes).full);
    cursor = history.current();
    std::vector<EvaluatedStaticMeshSection> oversized(WorldChanges::capacity + 1, rows.front());
    history.publish(compare_world_sections({}, oversized));
    EXPECT_TRUE(history.since(cursor, ChangeConsumer::ShadowCasters).full);
    EXPECT_TRUE(history.since(cursor, ChangeConsumer::Probes).full);
}
} // namespace
