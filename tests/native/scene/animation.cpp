#include "tests/support/environment.h"
#include "engine/assets/animation_asset.h"
#include "engine/assets/animation_codec.h"
#include "engine/assets/animation_edit.h"
#include "engine/assets/animation_retarget.h"
#include "engine/assets/gltf.h"
#include "engine/assets/native_asset_codec.h"
#include "engine/assets/native_import.h"
#include "engine/entity_graph/native_graph.h"
#include "engine/runtime/play_session.h"
#include "engine/scene/animation.h"
#include "engine/scene/authoring.h"
#include "engine/scene/scene_instances.h"
#include "engine/scene/render_world.h"
#include "engine/renderer/transport/ray_acceleration.h"
#include "thirdparty/nlohmann/json.hpp"

#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>

namespace {
using namespace tajs;
using namespace assets;
using namespace scene;
using namespace DirectX;
using Json = nlohmann::json;

using tajs::test::require;
void near(float actual, float expected, char const* message) { require(std::abs(actual - expected) < .0002F, message); }
void near(XMFLOAT3 actual, XMFLOAT3 expected, char const* message) {
    near(actual.x, expected.x, message);
    near(actual.y, expected.y, message);
    near(actual.z, expected.z, message);
}
template <class F> void rejects(F&& function, char const* message) {
    bool rejected = false;
    try {
        function();
    } catch (std::exception const&) {
        rejected = true;
    }
    require(rejected, message);
}
XMFLOAT4X4 store(FXMMATRIX matrix) {
    XMFLOAT4X4 value;
    XMStoreFloat4x4(&value, matrix);
    return value;
}

std::shared_ptr<MeshAsset> triangle() {
    auto mesh = std::make_shared<MeshAsset>();
    mesh->vertices = {
        {{0, 0, 0}, {0, 0, 1}, {}, {1, 0, 0, 1}}, {{1, 0, 0}, {0, 0, 1}, {}, {1, 0, 0, 1}}, {{0, 1, 0}, {0, 0, 1}, {}, {1, 0, 0, 1}}};
    mesh->indices = {0, 1, 2};
    mesh->max = {1, 1, 0};
    mesh->skin_vertices = {{0, 1}, {1, 1}, {2, 1}};
    mesh->skin_influences = {{0, 1}, {0, 1}, {0, 1}};
    mesh->morph_targets = {{.name = "Move", .positions = {{1, 0, 0}, {1, 0, 0}, {1, 0, 0}}}};
    return mesh;
}

void interpolation() {
    AnimationTrack       linear{.target = AnimationTarget::Node,
                                .index = 0,
                                .property = "translation",
                                .components = 3,
                                .times = {0, 2},
                                .values = {0, 0, 0, 4, 2, -6}};
    std::array<float, 4> out{};
    sample_animation_track(linear, 1, out);
    near({out[0], out[1], out[2]}, {2, 1, -3}, "Linear interpolation must use elapsed key time.");
    linear.interpolation = AnimationInterpolation::Step;
    sample_animation_track(linear, 1.99F, out);
    near({out[0], out[1], out[2]}, {}, "STEP holds the preceding key.");
    sample_animation_track(linear, 2, out);
    near({out[0], out[1], out[2]}, {4, 2, -6}, "STEP must expose the final key at its timestamp.");
    AnimationTrack cubic{.property = "weights",
                         .interpolation = AnimationInterpolation::CubicSpline,
                         .components = 1,
                         .times = {0, 2},
                         .values = {0, 0, 2, 0, 0, 0}};
    sample_animation_track(cubic, 1, out);
    near(out[0], .5F, "Cubic tangents must be multiplied by the key interval.");
    AnimationTrack quaternion{.property = "rotation", .components = 4, .times = {0, 2}, .values = {0, 0, 0, 1, 0, 0, 0, -1}};
    sample_animation_track(quaternion, 1, out);
    near(std::abs(out[3]), 1, "Quaternion LINEAR must choose the short arc, including opposite signed representations.");
    quaternion.interpolation = AnimationInterpolation::CubicSpline;
    quaternion.values = {0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0};
    sample_animation_track(quaternion, 1, out);
    float sum = 0;
    for (float value : out) {
        sum += value * value;
    }
    near(sum, 1, "Cubic quaternion output must be normalized after Hermite interpolation.");
}

void deformation() {
    auto mesh = triangle();
    mesh->skin_vertices = {{0, 8}, {8, 8}, {16, 8}};
    mesh->skin_influences.clear();
    std::vector<XMFLOAT4X4> joints;
    for (unsigned joint = 0; joint < 8; ++joint) {
        joints.push_back(store(XMMatrixTranslation(static_cast<float>(joint), 0, 0)));
    }
    for (unsigned vertex = 0; vertex < 3; ++vertex) {
        for (unsigned joint = 0; joint < 8; ++joint) {
            mesh->skin_influences.push_back({joint, .125F});
        }
    }
    validate_mesh_deformation(*mesh);
    auto posed = deform_mesh(*mesh, std::array{.5F}, joints);
    near(posed.vertices[0].position, {4, 0, 0}, "All eight influences and the morph delta must participate in skinning.");
    std::ranges::fill(joints, store(XMMatrixScaling(-2, 3, 4)));
    auto mirrored = deform_mesh(*mesh, std::array{.5F}, joints, &posed);
    near(mirrored.vertices[1].position, {-3, 0, 0}, "Morph displacements must be applied before the skin transform.");
    near(mirrored.vertices[0].normal, {0, 0, 1}, "Nonuniform mirrored joints need a finite inverse-transpose normal.");
    near(mirrored.vertices[0].tangent.w, -1, "Joint reflections must update tangent handedness.");
    require(mirrored.previous_pose_valid && mirrored.previous_positions.size() == 3, "Deformation must carry the actual prior pose.");
    near(mirrored.previous_positions[0], posed.vertices[0].position, "Previous motion positions must not be the bind pose.");
    std::array<std::uint32_t, 6> remap{0, 1, 2, 0, 2, 1};
    remap_mesh_deformation(*mesh, remap);
    require(mesh->skin_vertices.size() == 6 && mesh->morph_targets[0].positions.size() == 6,
            "Flat normal splitting must duplicate skin ranges and every morph stream.");
    auto malformed = triangle();
    malformed->skin_influences[0].weight = .5F;
    rejects([&] { validate_mesh_deformation(*malformed); }, "Non-normalized durable skin weights must be rejected.");

    auto flat_transform = store(XMMatrixScaling(1, 1, 0) * XMMatrixTranslation(4, 5, 6));
    auto flat = deform_mesh(*triangle(), std::array{0.F}, {}, nullptr, &flat_transform);
    near(flat.vertices[1].position, {5, 5, 6}, "A rank-two baked transform must retain exact surviving vertex coordinates.");
    near(flat.vertices[1].normal, {0, 0, 1}, "A cofactor normal must remain valid when the inverse does not exist.");
    auto collapsed_transform = store(XMMatrixScaling(0, 0, 0) * XMMatrixTranslation(4, 5, 6));
    auto collapsed = deform_mesh(*triangle(), std::array{0.F}, {}, &flat, &collapsed_transform);
    for (auto const& vertex : collapsed.vertices) {
        near(vertex.position, {4, 5, 6}, "Zero scale must not be replaced by an epsilon scale.");
    }
    near(collapsed.previous_positions[1], flat.vertices[1].position, "Baked previous positions must use the same world coordinate space.");
    auto orientation = direction_orientation(XMLoadFloat4x4(&collapsed_transform));
    require(!XMMatrixIsNaN(orientation) && !XMMatrixIsInfinite(orientation), "Missing optical axes must produce a finite frame.");
    near(XMVectorGetX(XMMatrixDeterminant(orientation)), 1, "The optical fallback must be an orthonormal rotation.");
    renderer::RayAcceleration rays;
    std::array                instances{renderer::RayInstanceInput{.blas = renderer::build_ray_blas(collapsed.vertices, collapsed.indices),
                                                                   .local_to_world = store(XMMatrixIdentity())}};
    rays.set_instances(instances);
    require(!rays.trace_nearest({.origin = {4, 5, 0}, .direction = {0, 0, 1}}),
            "Fully collapsed triangles cannot create phantom ray hits.");
}

AnimationSetAsset rig() {
    AnimationSetAsset source;
    source.nodes.resize(2);
    source.nodes[0].name = "Mesh";
    source.nodes[0].translation = {3, 0, 0};
    source.nodes[0].local_transform = store(XMMatrixTranslation(3, 0, 0));
    source.nodes[0].skin = 0;
    source.nodes[0].morph_weights = {0};
    source.nodes[1].name = "Joint";
    source.skins.push_back({.name = "Skin", .joints = {1}, .inverse_bind_matrices = {store(XMMatrixIdentity())}});
    AnimationClip clip{.name = "Move", .key = "Move", .duration_seconds = 2};
    clip.tracks.push_back({.target = AnimationTarget::Node,
                           .index = 1,
                           .property = "translation",
                           .components = 3,
                           .times = {0, 2},
                           .values = {0, 0, 0, 4, 0, 0}});
    clip.tracks.push_back(
        {.target = AnimationTarget::Node, .index = 0, .property = "weights", .components = 1, .times = {0, 2}, .values = {0, 1}});
    source.clips.push_back(std::move(clip));
    return source;
}

struct Placement {
    EntityId root, mesh;
};
Placement place_rig(EntityWorld& graph, AssetId animation, AssetId mesh, float x) {
    auto root = graph.insert(
        {.name = "Player", .position = {x, 0, 0}, .components = {.animation_player = AnimationPlayerComponent{.source = animation}}});
    auto placed = graph.insert(
        {.name = "Mesh",
         .position = {3, 0, 0},
         .parent = root,
         .components = {.static_mesh = StaticMeshComponent{.mesh = mesh}, .animation_node = AnimationNodeComponent{.index = 0}}});
    graph.insert({.name = "Joint", .parent = root, .components = {.animation_node = AnimationNodeComponent{.index = 1}}});
    return {root, placed};
}

EvaluatedStaticMeshSection const& section(RenderWorldSnapshot const& world, EntityId entity) {
    auto const found = std::ranges::find(world.sections, entity, &EvaluatedStaticMeshSection::id);
    require(found != world.sections.end(), "An evaluated animated mesh section is missing.");
    return *found;
}
XMFLOAT3 world_vertex(EvaluatedStaticMeshSection const& section) {
    XMFLOAT3 result;
    XMStoreFloat3(&result, XMVector3TransformCoord(XMLoadFloat3(&section.mesh->vertices[0].position), XMLoadFloat4x4(&section.transform)));
    return result;
}

TEST(SceneAnimation, NativeKeyEditsRejectStaleSelectionsAndKeepSplineTangents) {
    AssetDatabase database;
    auto          source = rig();
    auto&         track = source.clips[0].tracks[1];
    track.interpolation = AnimationInterpolation::CubicSpline;
    track.times = {0, 1, 2};
    track.values = {0, 0, .1F, .2F, .5F, .3F, .4F, 1, 0};
    auto const       id = database.create("Animation", source);
    auto const       revision = database.find(id)->revision;
    AnimationKeyEdit edit{revision, 0, 1, 1};
    EXPECT_THROW(edit_animation_key(database, id, edit, 0.F), std::invalid_argument);
    EXPECT_THROW(edit_animation_key(database, id, edit, 2.F), std::invalid_argument);
    EXPECT_EQ(database.find(id)->revision, revision);
    ASSERT_TRUE(edit_animation_key(database, id, edit, .75F));
    EXPECT_THROW(edit_animation_key(database, id, edit, 1.F), std::invalid_argument);
    edit.revision = database.find(id)->revision;
    edit.component = 0;
    ASSERT_TRUE(edit_animation_key(database, id, edit, .625F));
    auto const& changed = database.find(id)->get<AnimationSetAsset>()->clips[0].tracks[1];
    EXPECT_EQ(changed.times[1], .75F);
    EXPECT_FLOAT_EQ(animation_key_values(changed, 1)[0], .625F);
    auto expected = track.values;
    expected[4] = .625F;
    EXPECT_EQ(changed.values, expected);
}

TEST(SceneAnimation, ManualPreviewPreservesAuthoredAutoplay) {
    AssetDatabase database;
    auto const    animation = database.create("Animation", rig());
    auto const    mesh =
        database.create("Mesh", StaticMeshAsset{.primitives = {{.mesh = triangle()}}, .slots = {{.name = "Default", .material = {}}}});
    SceneDocument authored;
    auto const    placed = place_rig(authored, animation, mesh, 0);
    authored.patch<AnimationPlayerComponent>(placed.root, [](auto& player) { player.playing = true; });
    AnimationSystem preview(AnimationSystem::Playback::Manual);
    auto            extract = [&] { static_cast<void>(extract_render_world(authored, database, &preview)); };
    extract();
    EXPECT_FALSE(preview.advance(.1F));
    preview.play(placed.root, true);
    extract();
    EXPECT_TRUE(preview.advance(.1F));
    preview.reset();
    extract();
    EXPECT_FALSE(preview.playing());
    EXPECT_TRUE(authored.get<AnimationPlayerComponent>(placed.root).playing);
    runtime::PlaySession simulation(authored, database);
    EXPECT_TRUE(simulation.animation_playback().front().playing);
}

TEST(SceneAnimation, IndependentPlayersKeepDistinctClocksWhenSampledTogether) {
    AssetDatabase database;
    auto const    animation = database.create("Animation", rig());
    auto const    mesh =
        database.create("Mesh", StaticMeshAsset{.primitives = {{.mesh = triangle()}}, .slots = {{.name = "Default", .material = {}}}});
    SceneDocument             authored;
    std::array<Placement, 12> placed{};
    for (std::size_t i = 0; i < placed.size(); ++i)
        placed[i] = place_rig(authored, animation, mesh, static_cast<float>(i));
    AnimationSystem                      system;
    std::shared_ptr<AnimationExtraction> cache;
    auto world = extract_render_world(authored, database, &system, nullptr, {}, {}, {}, ParticleExtraction::Sections, &cache);
    ASSERT_TRUE(cache);
    for (auto offset : {0.F, .25F, .5F}) {
        for (std::size_t i = 0; i < placed.size(); ++i)
            system.seek(placed[i].root, offset + static_cast<float>(i) * .125F);
        ASSERT_TRUE(update_animation_world(world, *cache, database, system, nullptr, {}));
        for (std::size_t i = 0; i < placed.size(); ++i) {
            float const x = static_cast<float>(i);
            near(world_vertex(section(world, placed[i].mesh)), {x + 2.5F * (offset + x * .125F), 0, 0}, "Player sampled another clock.");
        }
    }
}

TEST(SceneAnimation, DeformationRangesPreserveBoundsAndPropagateInvalidJoints) {
    auto                  mesh = triangle();
    constexpr std::size_t count = 32771;
    mesh->vertices.resize(count, mesh->vertices.front());
    mesh->skin_vertices.resize(count, {0, 1});
    mesh->morph_targets.front().positions.resize(count, {1, 0, 0});
    mesh->vertices.back().position = {-12, 9, 2};
    mesh->vertices[count / 2].position = {42, -3, 1};
    std::array joints{store(XMMatrixTranslation(2, 3, 4))};
    auto const world = deform_mesh(*mesh, std::array{.5F}, joints);
    near(world.min, {-9.5F, 0, 4}, "Minimum must include every range.");
    near(world.max, {44.5F, 12, 6}, "Maximum must include every range.");
    near(world.vertices.back().position, {-9.5F, 12, 6}, "Uneven final range was not deformed.");
    mesh->skin_vertices.back() = {3, 1};
    mesh->skin_influences.push_back({1, 1});
    EXPECT_THROW(static_cast<void>(deform_mesh(*mesh, std::array{.5F}, joints)), std::invalid_argument);
}

TEST(SceneAnimation, CachedPoseMatchesFullExtractionAndPreservesStaticRows) {
    AssetDatabase database;
    auto const    animation = database.create("Animation", rig());
    auto const    mesh =
        database.create("Mesh", StaticMeshAsset{.primitives = {{.mesh = triangle()}}, .slots = {{.name = "Default", .material = {}}}});
    SceneDocument                        authored;
    auto const                           fixed = place_mesh(authored, mesh, "Static", {-10, 0, 0});
    auto const                           placed = place_rig(authored, animation, mesh, 10);
    AnimationSystem                      system, reference;
    std::shared_ptr<AnimationExtraction> cache;
    auto world = extract_render_world(authored, database, &system, nullptr, {}, {}, {}, ParticleExtraction::Sections, &cache);
    ASSERT_TRUE(cache);
    ASSERT_TRUE(world.animation_layout);
    ASSERT_EQ(world.animation_layout->dynamic_sections.size(), 1U);
    EXPECT_EQ(world.sections.at(world.animation_layout->dynamic_sections.front()).id, placed.mesh);
    auto const original = world_vertex(section(world, fixed));
    auto const layout = world.animation_layout;
    static_cast<void>(extract_render_world(authored, database, &reference));
    for (auto time : {.25F, 1.F, .5F, 0.F}) {
        system.seek(placed.root, time);
        reference.seek(placed.root, time);
        ASSERT_TRUE(update_animation_world(world, *cache, database, system, nullptr, {}));
        auto const full = extract_render_world(authored, database, &reference);
        EXPECT_EQ(layout, world.animation_layout);
        near(world_vertex(section(world, fixed)), original, "Static section changed.");
        near(world_vertex(section(world, placed.mesh)), world_vertex(section(full, placed.mesh)), "Cached skinning differs.");
        near(world.bounds.min, full.bounds.min, "Minimum bounds differ.");
        near(world.bounds.max, full.bounds.max, "Maximum bounds differ.");
    }
    auto replacement = extract_render_world(authored, database, &system);
    EXPECT_FALSE(update_animation_world(replacement, *cache, database, system, nullptr, {}));
}

TEST(SceneAnimation, TimedCrossfadeAndPlayPreview) {
    using namespace std::chrono_literals;
    AssetDatabase database;
    auto          source = rig();
    AnimationClip lift{.name = "Lift", .key = "Lift", .duration_seconds = 2};
    lift.tracks.push_back({.target = AnimationTarget::Node,
                           .index = 1,
                           .property = "translation",
                           .components = 3,
                           .times = {0, 2},
                           .values = {0, 0, 0, 0, 8, 0}});
    lift.tracks.push_back({.target = AnimationTarget::Node,
                           .index = 1,
                           .property = "rotation",
                           .components = 4,
                           .times = {0, 2},
                           .values = {0, 0, 1, 0, 0, 0, 1, 0}});
    source.clips.push_back(lift);
    auto const animation = database.create("Animation", source);
    auto const mesh =
        database.create("Mesh", StaticMeshAsset{.primitives = {{.mesh = triangle()}}, .slots = {{.name = "Default", .material = {}}}});
    SceneDocument   authored;
    auto const      placed = place_rig(authored, animation, mesh, 10);
    AnimationSystem system;
    auto const      sample = [&] { return world_vertex(section(extract_render_world(authored, database, &system), placed.mesh)); };
    near(sample(), {10, 0, 0}, "Start at bind pose.");
    ASSERT_TRUE(system.advance(.5F));
    auto const before = sample();
    EXPECT_THROW(system.transition(placed.root, 1, -.1F), std::invalid_argument);
    EXPECT_THROW(system.transition(placed.root, 2, 1.F), std::out_of_range);
    system.transition(placed.root, 1, 1.F);
    near(sample(), before, "Weight zero must preserve the outgoing pose.");
    EXPECT_THROW(system.transition(placed.root, 0, 1.F), std::logic_error);
    ASSERT_TRUE(system.advance(.5F));
    auto const half = sample();
    // At halfway, the outgoing joint is at (2,0), incoming at (0,2). The
    // remaining .25 morph offset rotates 90 degrees around Z into positive Y.
    near(half, {11, 1.25F, 0}, "Sample both clips before blending rotation, translation and unmatched morph channels.");
    system.play(placed.root, false);
    EXPECT_FALSE(system.advance(.5F));
    near(sample(), half, "Pausing must freeze both clocks.");
    system.play(placed.root, true);
    ASSERT_TRUE(system.advance(.5F));
    near(sample(), {10, 4, 0}, "Complete on the destination clock.");
    EXPECT_FALSE(system.playback().front().transition);
    system.transition(placed.root, 0, 0);
    system.seek(placed.root, .5F);
    system.transition(placed.root, 1, 1.F);
    for (unsigned i = 0; i < 4U; ++i) {
        ASSERT_TRUE(system.advance(.125F));
        static_cast<void>(sample());
    }
    near(sample(), half, "Frame subdivision cannot affect the pose.");
    system.seek(placed.root, 0);
    EXPECT_FALSE(system.playback().front().transition);

    runtime::PlaySession play(authored, database);
    auto const           revision = play.scene_revision();
    auto const           layout = play.world().animation_layout;
    ASSERT_TRUE(layout);
    play.set_preview_camera({.position = {2, 3, -5}});
    play.input({.type = core::InputType::KeyDown, .key = 'N'});
    play.input({.type = core::InputType::KeyUp, .key = 'N'});
    play.advance(100ms);
    auto const state = play.animation_playback();
    ASSERT_EQ(state.size(), 1U);
    ASSERT_TRUE(state.front().transition);
    EXPECT_EQ(state.front().clip, 1U);
    EXPECT_EQ(state.front().transition->from_clip, 0U);
    EXPECT_FLOAT_EQ(state.front().transition->duration_seconds, .25F);
    EXPECT_NEAR(state.front().transition->weight(), .4F, .0001F);
    EXPECT_GT(play.scene_revision(), revision);
    EXPECT_EQ(play.world().animation_layout, layout);
    EXPECT_FLOAT_EQ(play.world().camera.position.z, -5.F);
    EXPECT_GT(world_vertex(section(play.world(), placed.mesh)).y, 0.F);
    auto const scene_id = new_asset_id();
    auto const checkpoint = play.save_state(scene_id);
    auto       reimported = database;
    std::ranges::reverse(source.clips);
    reimported.replace(animation, source);
    auto       restored = runtime::PlaySession::restore_state(checkpoint, scene_id, authored, reimported);
    auto const resumed = restored->animation_playback();
    ASSERT_TRUE(resumed.front().transition);
    EXPECT_EQ(resumed.front().clip, 0U);
    EXPECT_EQ(resumed.front().transition->from_clip, 1U);
    EXPECT_DOUBLE_EQ(resumed.front().time_seconds, state.front().time_seconds);
    near(world_vertex(section(restored->world(), placed.mesh)), world_vertex(section(play.world(), placed.mesh)),
         "Restore both active clips by key.");
    restored->advance(100ms);
    restored->advance(100ms);
    play.advance(100ms);
    play.advance(100ms);
    EXPECT_FALSE(play.animation_playback().front().transition);
    near(world_vertex(section(play.world(), placed.mesh)), {10, 1.2F, 0}, "Fixed ticks must reach the advancing destination.");
    near(world_vertex(section(restored->world(), placed.mesh)), {10, 1.2F, 0}, "Restored transitions continue on the same clock.");
    EXPECT_EQ(authored.get<AnimationPlayerComponent>(placed.root).clip, 0U);
    EXPECT_EQ(play.level().get<AnimationPlayerComponent>(placed.root).clip, 0U);
    EXPECT_EQ(database.find(animation)->get<AnimationSetAsset>()->clips[1].tracks[0].values, lift.tracks[0].values);
}

TEST(SceneAnimation, TwoBoneRetargetAndReachLimits) {
    auto const rig_with_arm = [](TwoBoneChain chain, XMFLOAT3 upper, XMFLOAT3 lower) {
        AnimationSetAsset rig_data;
        rig_data.nodes.resize(3);
        auto& root = rig_data.nodes[chain.root];
        auto& elbow = rig_data.nodes[chain.middle];
        auto& hand = rig_data.nodes[chain.end];
        root.name = "Shoulder";
        elbow.name = "Elbow";
        hand.name = "Hand";
        elbow.parent = chain.root;
        hand.parent = chain.middle;
        elbow.translation = upper;
        hand.translation = lower;
        elbow.local_transform = store(XMMatrixTranslationFromVector(XMLoadFloat3(&upper)));
        hand.local_transform = store(XMMatrixTranslationFromVector(XMLoadFloat3(&lower)));
        auto const inverse_elbow = XMMatrixTranslationFromVector(XMVectorNegate(XMLoadFloat3(&upper)));
        auto const inverse_hand = inverse_elbow * XMMatrixTranslationFromVector(XMVectorNegate(XMLoadFloat3(&lower)));
        rig_data.skins.push_back({.name = "Arm",
                                  .joints = {chain.root, chain.middle, chain.end},
                                  .inverse_bind_matrices = {store(XMMatrixIdentity()), store(inverse_elbow), store(inverse_hand)}});
        return rig_data;
    };
    constexpr TwoBoneChain from{0, 1, 2}, to{2, 0, 1};
    auto                   source = rig_with_arm(from, {1, 0, 0}, {1, 0, 0});
    auto                   target = rig_with_arm(to, {0, 1.25F, 0}, {0, .75F, 0});
    AnimationClip          bend{.name = "Bend", .key = "arm/bend", .duration_seconds = 1};
    bend.tracks.push_back({.target = AnimationTarget::Node,
                           .index = from.middle,
                           .property = "rotation",
                           .components = 4,
                           .times = {0, 1},
                           .values = {0, 0, 0, 1, 0, 0, .70710678F, .70710678F}});
    source.clips.push_back(bend);
    auto const authored_source = encode_animation_asset(source);
    auto const authored_target = encode_animation_asset(target);
    auto const transferred = retarget_two_bone_clip(source, 0, from, target, to);
    EXPECT_GT(transferred.maximum_copied_error_m, 2.F);
    EXPECT_LT(transferred.maximum_solved_error_m, .0001F);
    ASSERT_EQ(transferred.clip.tracks.size(), 2U);
    EXPECT_EQ(transferred.clip.tracks.front().index, to.root);
    EXPECT_EQ(transferred.clip.tracks.back().index, to.middle);
    EXPECT_EQ(transferred.clip.tracks.front().times.size(), 31U);
    auto preview = target;
    preview.clips.push_back(transferred.clip);
    validate_animation_set(preview);
    // Sample the detached tracks through the engine's pose evaluator.
    AssetDatabase database;
    auto const    id = database.create("Preview", preview);
    EntityWorld   graph;
    auto const    player = graph.insert({.name = "Player", .components = {.animation_player = AnimationPlayerComponent{.source = id}}});
    auto          bind = [&](EntityId parent, std::uint32_t node) {
        auto const& rest = preview.nodes[node];
        return graph.insert({.name = rest.name,
                             .position = rest.translation,
                             .parent = parent,
                             .components = {.animation_node = AnimationNodeComponent{.index = node}}});
    };
    auto const      hand = bind(bind(bind(player, to.root), to.middle), to.end);
    AnimationSystem animation;
    auto            initial = graph;
    animation.evaluate(initial, database);
    animation.seek(player, 1.F);
    auto evaluated = graph;
    animation.evaluate(evaluated, database);
    EntityTransforms transforms(evaluated);
    near(transforms.position(*transforms.index(hand)), {1, 1, 0}, "Different bone axes and lengths must reproduce the source endpoint.");
    auto const extended = solve_two_bone_ik(target, to, {0, -4, 0}, {0, 1, 0});
    near(extended.end_offset, {0, -2, 0}, "Antiparallel goals clamp to full extension.");
    auto const folded = solve_two_bone_ik(source, from, {}, {0, 1, 0});
    near(folded.end_offset, {}, "Equal bones can fold all the way to their root.");
    auto const close = solve_two_bone_ik(target, to, {.1F, 0, 0}, {0, 1, 0});
    near(close.end_offset, {.5F, 0, 0}, "A shorter forearm leaves an inner reach limit.");
    EXPECT_THROW((void)solve_two_bone_ik(target, from, {}, {}), std::invalid_argument);
    EXPECT_THROW((void)retarget_two_bone_clip(source, 0, from, target, to, 0), std::invalid_argument);
    EXPECT_EQ(encode_animation_asset(source), authored_source);
    EXPECT_EQ(encode_animation_asset(target), authored_target);
}

void playback_and_codec(std::filesystem::path const& directory) {
    AssetDatabase database;
    auto          source = rig();
    validate_animation_set(source);
    auto const  animation = database.create("Animation", source);
    auto        mesh = triangle();
    auto const  mesh_id = database.create("Mesh", StaticMeshAsset{.primitives = {{.mesh = mesh}}, .slots = {{.name = "Default"}}});
    EntityWorld authored;
    auto const  first = place_rig(authored, animation, mesh_id, 10);
    auto const  second = place_rig(authored, animation, mesh_id, 20);
    std::vector<EntityId> order(authored.entities().begin(), authored.entities().end());
    std::ranges::reverse(order);
    authored.reorder(order);
    AnimationSystem system;
    auto            initial = extract_render_world(authored, database, &system);
    near(world_vertex(section(initial, first.mesh)), {10, 0, 0}, "glTF mesh-node transform must cancel in the skin palette.");
    system.play(second.root, false);
    auto repeated = extract_render_world(authored, database, &system);
    require(section(repeated, first.mesh).mesh == section(initial, first.mesh).mesh,
            "An unchanged pose must reuse immutable geometry and avoid another BLAS upload.");
    require(system.advance(1), "Playing clips must advance without an authoring transaction.");
    auto next = extract_render_world(authored, database, &system);
    near(world_vertex(section(next, first.mesh)), {12.5F, 0, 0}, "The posed mesh must combine animated morphs, joints and root placement.");
    near(world_vertex(section(next, second.mesh)), {20, 0, 0}, "Separate placed players must have independent playback clocks.");
    auto const& moved = section(next, first.mesh).mesh;
    require(moved->previous_pose_source.lock() == section(initial, first.mesh).mesh,
            "The prior-pose weak reference must identify the last published pose for view history validation.");
    require(authored.get<TransformComponent>(first.mesh).position.x == 3 &&
                authored.get<AnimationPlayerComponent>(first.root).time_seconds == 0,
            "Evaluating animation must leave authored transform/time values untouched.");
    system.play(first.root, false);
    require(!system.advance(1), "Paused clips cannot advance.");
    auto paused = extract_render_world(authored, database, &system);
    require(section(paused, first.mesh).mesh == moved, "Paused pose publication must be stable.");
    system.seek(first.root, 2);
    auto last = extract_render_world(authored, database, &system);
    near(world_vertex(section(last, first.mesh)), {15, 0, 0}, "Scrubbing must reach the final key exactly, even for looping clips.");
    require(!section(last, first.mesh).mesh->previous_pose_valid && section(last, first.mesh).mesh->previous_pose_source.expired(),
            "A scrub cut must invalidate deformation history instead of describing an unrendered continuous step.");
    system.play(first.root, true);
    system.advance(.5F);
    auto loop = extract_render_world(authored, database, &system);
    near(world_vertex(section(loop, first.mesh)), {11.25F, 0, 0}, "Restarting a finished preview should begin at zero.");
    auto reverse = authored.get<AnimationPlayerComponent>(first.root);
    reverse.speed = -1;
    reverse.time_seconds = 2;
    reverse.loop = false;
    authored.set(first.root, reverse);
    static_cast<void>(extract_render_world(authored, database, &system));
    system.advance(.5F);
    auto reversed = extract_render_world(authored, database, &system);
    near(world_vertex(section(reversed, first.mesh)), {13.75F, 0, 0}, "Negative playback speed must evaluate backwards.");

    auto rest = source;
    rest.clips.clear();
    rest.nodes[0].morph_weights = {.25F};
    auto const      rest_id = database.create("Rest only", rest);
    EntityWorld     rest_graph;
    auto const      rest_instance = place_rig(rest_graph, rest_id, mesh_id, 30);
    AnimationSystem rest_system;
    auto            rest_world = extract_render_world(rest_graph, database, &rest_system);
    near(world_vertex(section(rest_world, rest_instance.mesh)), {30.25F, 0, 0},
         "Unanimated source morph weights and skin bind transforms must still be evaluated.");
    require(!rest_system.playing(), "A rest-only rig must not continuously request redraws.");

    auto decoded_graph = decode_native_graph(encode_native_graph(authored));
    require(decoded_graph.get<AnimationPlayerComponent>(first.root) == reverse &&
                decoded_graph.get<AnimationNodeComponent>(first.mesh).index == 0,
            "Native graph roundtrip must retain player and node-binding components.");
    auto const references = inspect_native_graph_references(encode_native_graph(authored));
    require(std::ranges::find(references.dependencies, animation) != references.dependencies.end(),
            "Animation source references must be visible to project dependency checks.");
    auto const encoded = encode_native_asset(*database.find(animation), directory);
    auto       decoded = decode_native_asset(encoded, directory);
    require(decoded.get<AnimationSetAsset>()->clips[0].tracks[1].values == source.clips[0].tracks[1].values,
            "Animation keys must survive native asset storage.");
    auto const  mesh_text = encode_native_asset(*database.find(mesh_id), directory);
    auto        mesh_record = decode_native_asset(mesh_text, directory);
    auto const& restored = *mesh_record.get<StaticMeshAsset>()->primitives[0].mesh;
    require(restored.skin_vertices.size() == 3 && restored.morph_targets.size() == 1 && restored.previous_positions.empty(),
            "Mesh bulk v3 must retain authored deformation streams and exclude transient motion history.");
    auto malformed = source;
    malformed.nodes[1].parent = 1;
    rejects([&] { validate_animation_set(malformed); }, "Cycles in the full skeleton hierarchy must be rejected.");
    malformed = source;
    malformed.clips[0].tracks[0].property = "unknown";
    rejects([&] { validate_animation_set(malformed); }, "Unknown animation behavior must not be silently ignored.");
}

void catalog_indexes(std::filesystem::path const& directory) {
    auto const    first_source = directory / "source-a.gltf", second_source = directory / "source-b.gltf";
    AssetDatabase database;
    auto const    first = database.create("First", MaterialAsset{}, "Materials", first_source, "material:First");
    auto const    second = database.create("Second", MaterialAsset{}, "Materials", first_source, "material:Second");
    require(database.find(first_source, "material:First")->id == first, "Source lookup must use the catalog index.");
    database.rename(first, "Renamed");
    database.move(first, "Other");
    auto const replacement = database.create("First", MaterialAsset{}, "Materials");
    auto const copy = database.duplicate(first, "Copy");
    require(!database.find(first_source, "material:Missing"), "Missing source keys must remain absent.");
    rejects([&] { database.rename(second, "First"); }, "Indexed name collisions must retain folder uniqueness.");
    database.erase(replacement);
    database.rename(second, "First");
    auto reconstructed = AssetDatabase::from_records(std::vector(database.records().begin(), database.records().end()));
    reconstructed.validate();
    require(reconstructed.find(first_source, "material:First")->id == first,
            "Loading a native catalog must rebuild source and name indexes.");
    ImportProvenance provenance{.group = new_asset_id(), .importer = "gltf", .original_source = first_source};
    reconstructed.set_import_source(first, second_source, provenance);
    require(!reconstructed.find(first_source, "material:First") && reconstructed.find(second_source, "material:First")->id == first,
            "Relinking must preserve the indexed source key and update the source locator.");
    reconstructed.erase(copy);
    reconstructed.erase(first);
    reconstructed.validate();
    require(!reconstructed.find(second_source, "material:First"), "Erasing imported assets must remove stale source-index entries.");
}

void collapsed_poses() {
    AssetDatabase database;
    auto          mesh = triangle();
    mesh->skin_vertices.clear();
    mesh->skin_influences.clear();
    mesh->morph_targets.clear();
    auto const mesh_id = database.create("Collapsed mesh", StaticMeshAsset{.primitives = {{.mesh = mesh}}, .slots = {{.name = "Default"}}});
    AnimationSetAsset source;
    source.nodes.resize(1);
    for (auto interpolation : {AnimationInterpolation::Step, AnimationInterpolation::Linear, AnimationInterpolation::CubicSpline}) {
        AnimationTrack track{.property = "scale", .interpolation = interpolation, .components = 3, .times = {0, .5F, 1, 1.5F, 2}};
        for (float scale : {1.F, 0.F, 1.F, 0.F, 1.F}) {
            if (interpolation == AnimationInterpolation::CubicSpline) {
                track.values.insert(track.values.end(), {0, 0, 0});
            }
            track.values.insert(track.values.end(), {scale, scale, scale});
            if (interpolation == AnimationInterpolation::CubicSpline) {
                track.values.insert(track.values.end(), {0, 0, 0});
            }
        }
        auto const key = "Collapse " + std::to_string(source.clips.size());
        source.clips.push_back({.name = key, .key = key, .duration_seconds = 2, .tracks = {std::move(track)}});
    }
    source.clips.push_back({.name = "Flat",
                            .key = "Flat",
                            .duration_seconds = 2,
                            .tracks = {{.property = "scale", .components = 3, .times = {0, 2}, .values = {1, 1, 0, 1, 1, 0}},
                                       {.property = "translation", .components = 3, .times = {0, 2}, .values = {0, 0, 0, 2, 0, 0}}}});
    auto const  source_id = database.create("Collapse clips", source);
    EntityWorld authored;
    auto const  root = authored.insert(
        {.name = "Player", .position = {4, 5, 6}, .components = {.animation_player = AnimationPlayerComponent{.source = source_id}}});
    auto const entity = authored.insert(
        {.name = "Collapsed geometry",
         .parent = root,
         .components = {.static_mesh = StaticMeshComponent{.mesh = mesh_id}, .animation_node = AnimationNodeComponent{.index = 0}}});
    auto const camera = authored.insert({.name = "Camera", .parent = entity, .components = {.camera = CameraComponent{}}});
    authored.insert({.name = "Light", .parent = entity, .components = {.light = LightComponent{.kind = LightKind::Spot}}});
    auto const      encoded = encode_native_graph(authored);
    AnimationSystem system;
    static_cast<void>(extract_render_world(authored, database, &system));
    for (std::uint32_t clip = 0; clip < 3; ++clip) {
        system.select_clip(root, clip);
        system.seek(root, .5F);
        auto        collapsed = extract_render_world(authored, database, &system);
        auto const& result = section(collapsed, entity);
        require(result.mesh != mesh && result.transform._11 == 1 && result.transform._22 == 1 && result.transform._33 == 1,
                "A singular evaluated placement must bake exact vertices into an invertible identity instance.");
        for (auto const& vertex : result.mesh->vertices) {
            near(vertex.position, {4, 5, 6}, "Zero-scale keys must collapse exactly without an inflated scale.");
        }
        require(result.mesh->indices == mesh->indices, "Collapsed poses must preserve source primitive identities.");
        auto repeat = extract_render_world(authored, database, &system);
        require(section(repeat, entity).mesh == result.mesh, "Paused collapsed poses must reuse their immutable mesh.");
        auto posed = authored;
        system.evaluate(posed, database);
        rejects([&] { static_cast<void>(validate_graph(posed)); },
                "Authoring validation must continue to reject singular editable transforms.");
        auto const transforms = validate_graph(posed, TransformValidation::FiniteAffine);
        auto const optics = evaluate_entity_camera(posed, camera, transforms);
        require(!XMMatrixIsNaN(optics.view()) && !XMMatrixIsInfinite(optics.view()),
                "A fully collapsed camera needs a finite deterministic optical frame.");
        near(optics.position, {4, 5, 6}, "An optical fallback cannot alter the exact collapsed position.");
        require(collapsed.lights.size() == 1 && std::isfinite(collapsed.lights[0].properties.direction.z),
                "A collapsed spotlight must retain a finite direction and position.");
        auto                      blas = renderer::build_ray_blas(result.mesh->vertices, result.mesh->indices);
        renderer::RayAcceleration rays;
        std::array                instances{renderer::RayInstanceInput{.blas = blas, .local_to_world = result.transform}};
        rays.set_instances(instances);
        require(!rays.trace_nearest({.origin = {4, 5, 0}, .direction = {0, 0, 1}}),
                "An all-collapsed BLAS must be valid but cannot report a triangle hit.");
    }
    system.select_clip(root, 3);
    system.seek(root, 1);
    auto        flat = extract_render_world(authored, database, &system);
    auto const& initial = section(flat, entity);
    near(initial.mesh->vertices[0].position, {5, 5, 6}, "Rank-two baking must preserve the complete animated translation.");
    near(initial.mesh->vertices[1].position, {6, 5, 6}, "Single-axis collapse must retain surviving geometry instead of hiding it.");
    near(initial.mesh->vertices[0].normal, {0, 0, 1}, "Cofactors must preserve the surviving surface normal when no inverse exists.");
    system.advance(.25F);
    auto        moved = extract_render_world(authored, database, &system);
    auto const& next = section(moved, entity);
    require(next.mesh->previous_pose_source.lock() == initial.mesh, "Continuous world-space poses need exact prior-pose provenance.");
    near(next.mesh->previous_positions[0], initial.mesh->vertices[0].position,
         "World-space motion must retain the previous world-space vertex.");
    require(encode_native_graph(authored) == encoded, "Evaluating singular poses must leave authoring data unchanged.");

    auto skinned_source = rig();
    skinned_source.clips[0].tracks.push_back({.property = "scale", .components = 3, .times = {0, 2}, .values = {0, 0, 0, 0, 0, 0}});
    auto const skin_animation = database.create("Singular skinned placement", skinned_source);
    auto const skinned_mesh =
        database.create("Skinned geometry", StaticMeshAsset{.primitives = {{.mesh = triangle()}}, .slots = {{.name = "Default"}}});
    EntityWorld     skinned_graph;
    auto const      placed = place_rig(skinned_graph, skin_animation, skinned_mesh, 10);
    AnimationSystem skin_system;
    static_cast<void>(extract_render_world(skinned_graph, database, &skin_system));
    skin_system.advance(1);
    auto skinned = extract_render_world(skinned_graph, database, &skin_system);
    near(world_vertex(section(skinned, placed.mesh)), {12.5F, 0, 0},
         "A singular mesh node must use joint-world skinning without inverse(meshWorld), preserving unaffected joints.");
}

void optical_and_material_tracks() {
    AssetDatabase database;
    MaterialAsset material;
    auto const    material_id = database.create("Animated material", material);
    auto          base = triangle();
    base->skin_vertices.clear();
    base->skin_influences.clear();
    base->morph_targets.clear();
    auto const mesh_id = database.create(
        "Optical mesh", StaticMeshAsset{.primitives = {{.mesh = base}}, .slots = {{.name = "Default", .material = material_id}}});
    AnimationSetAsset source;
    source.nodes.resize(3);
    source.nodes[1].camera = 0;
    source.nodes[2].light = 0;
    source.nodes[2].light_intensity = 100;
    source.nodes[2].parent = 0;
    source.camera_count = source.light_count = 1;
    source.materials = {material_id};
    AnimationClip clip{.name = "Optics", .key = "Optics", .duration_seconds = 2};
    auto track = [&](AnimationTarget target, std::uint32_t index, std::string property, unsigned count, std::vector<float> values) {
        clip.tracks.push_back({.target = target,
                               .index = index,
                               .property = std::move(property),
                               .components = count,
                               .times = {0, 2},
                               .values = std::move(values)});
    };
    track(AnimationTarget::Camera, 0, "perspective/yfov", 1, {.5F, 1.5F});
    track(AnimationTarget::Node, 1, "translation", 3, {0, 0, 0, 0, 0, 2});
    track(AnimationTarget::Light, 0, "color", 3, {0, 0, 0, 1, .5F, .25F});
    track(AnimationTarget::Light, 0, "range", 1, {4, 8});
    track(AnimationTarget::Material, 0, "pbrMetallicRoughness/baseColorFactor", 4, {.2F, .4F, .6F, .5F, .8F, .6F, .4F, 1});
    track(AnimationTarget::Material, 0, "pbrMetallicRoughness/baseColorTexture/extensions/KHR_texture_transform/offset", 2, {0, 0, 1, 2});
    track(AnimationTarget::Material, 0, "emissiveFactor", 3, {0, 0, 0, 1, .5F, .25F});
    track(AnimationTarget::Material, 0, "extensions/KHR_materials_emissive_strength/emissiveStrength", 1, {0, 4});
    track(AnimationTarget::Node, 0, "visibility", 1, {1, 0});
    clip.tracks.back().interpolation = AnimationInterpolation::Step;
    source.clips.push_back(std::move(clip));
    auto duplicate = source;
    duplicate.clips[0].tracks.push_back(duplicate.clips[0].tracks[4]);
    validate_animation_set(duplicate);
    duplicate.clips[0].tracks.back().values[0] += .1F;
    rejects([&] { validate_animation_set(duplicate); },
            "Conflicting material animation curves must still fail even when identical duplicates are accepted.");
    duplicate.clips[0].tracks.back() = duplicate.clips[0].tracks[4];
    duplicate.clips[0].tracks.back().interpolation = AnimationInterpolation::Step;
    rejects([&] { validate_animation_set(duplicate); }, "Duplicate material animation targets cannot disagree on interpolation.");
    auto const    animation_id = database.create("Optical animation", source);
    SceneDocument authored;
    auto root = authored.insert({.name = "Player", .components = {.animation_player = AnimationPlayerComponent{.source = animation_id}}});
    auto mesh = authored.insert(
        {.name = "Mesh",
         .parent = root,
         .components = {.static_mesh = StaticMeshComponent{.mesh = mesh_id}, .animation_node = AnimationNodeComponent{.index = 0}}});
    auto camera = authored.insert({.name = "Camera",
                                   .parent = root,
                                   .components = {.camera = CameraComponent{}, .animation_node = AnimationNodeComponent{.index = 1}}});
    authored.active_camera = camera;
    authored.insert({.name = "Light",
                     .parent = mesh,
                     .components = {.light = LightComponent{LightKind::Point, {.color = {}, .intensity = 0, .range = 4}},
                                    .animation_node = AnimationNodeComponent{.index = 2}}});
    AnimationSystem system;
    static_cast<void>(extract_render_world(authored, database, &system));
    system.advance(1);
    auto world = extract_render_world(authored, database, &system);
    near(world.camera.position, {0, 0, 1}, "Animated camera transforms must reach the active runtime camera.");
    near(world.camera.vertical_fov_degrees, XMConvertToDegrees(1.F), "Camera pointer angles must convert radians to native degrees.");
    require(world.lights.size() == 1, "Animated light placement must remain present.");
    near(world.lights[0].properties.color, {.5F, .25F, .125F}, "Animated light color must retain independent RGB channels.");
    near(world.lights[0].properties.intensity, 100 * rec709_luminance({.5F, .25F, .125F}),
         "Animating from black must retain the source candela before native luminance normalization.");
    near(world.lights[0].properties.range, 6, "Animated range must retain meters.");
    auto const& shaded = section(world, mesh).material;
    near(shaded.base_color, {.5F, .5F, .5F}, "Material animation pointers must affect the placed material copy.");
    near(shaded.opacity, .75F, "baseColorFactor animation includes alpha.");
    near(shaded.base_color_texture.transform.offset[0], .5F, "UV pointer animation must update the sampled binding transform.");
    near(shaded.emission, {.5F, .25F, .125F}, "Emissive factor must stay independent from strength, including from zero.");
    near(shaded.emission_strength, 2, "Emissive strength must remain independently animated.");
    require(database.find(material_id)->get<MaterialAsset>()->surface.base_color.x == material.surface.base_color.x,
            "Animation must never modify a shared authored material asset.");
    std::shared_ptr<AnimationExtraction> cache;
    auto cached = extract_render_world(authored, database, &system, nullptr, {}, {}, {}, ParticleExtraction::Sections, &cache);
    require(cache && cached.animation_layout, "Animated material pointers should support pose updates.");
    system.seek(root, .5F);
    require(update_animation_world(cached, *cache, database, system, nullptr, {}), "A stable pose should reuse the layout.");
    system.seek(root, 1.F);
    require(update_animation_world(cached, *cache, database, system, nullptr, {}), "Seeking back should reuse the layout.");
    near(cached.camera.position, world.camera.position, "Cached camera position must not accumulate offsets.");
    near(cached.lights.at(0).properties.intensity, world.lights.at(0).properties.intensity, "Cached light intensity differs.");
    near(section(cached, mesh).material.base_color_texture.transform.offset[0], .5F, "Cached UV animation differs.");
    system.seek(root, 2);
    auto const initial_layout = cached.animation_layout;
    require(update_animation_world(cached, *cache, database, system, nullptr, {}) && cached.animation_layout != initial_layout &&
                cached.sections.empty() && cached.lights.empty(),
            "Visibility must remove hidden rows and replace the layout.");
    near(cached.bounds.min, RenderWorldSnapshot{}.bounds.min, "Hidden pose retained stale minimum.");
    near(cached.bounds.max, RenderWorldSnapshot{}.bounds.max, "Hidden pose retained stale maximum.");
    system.seek(root, 1.F);
    require(update_animation_world(cached, *cache, database, system, nullptr, {}) && cached.sections.size() == world.sections.size() &&
                !cached.lights.empty(),
            "Visible rows and lights must return after seeking back.");
    system.seek(root, 2.F);
    auto hidden = extract_render_world(authored, database, &system);
    require(hidden.sections.empty() && hidden.lights.empty(),
            "STEP visibility must hide the animated mesh and descendant lights at the key boundary.");
    near(hidden.camera.position, {0, 0, 2}, "Visual visibility must not suppress an unrelated active camera.");

    // Both static placements are far from the origin. Empty pose defaults
    // must not enlarge the bounds after the animated mesh disappears.
    place_mesh(authored, mesh_id, "Static A", {12, 14, 16});
    place_mesh(authored, mesh_id, "Static B", {22, 24, 26});
    cached = extract_render_world(authored, database, &system, nullptr, {}, {}, {}, ParticleExtraction::Sections, &cache);
    for (float time : {1.F, 2.F, 2.F, 0.F}) {
        system.seek(root, time);
        require(cache && update_animation_world(cached, *cache, database, system, nullptr, {}), "Missing mixed pose update.");
        auto const full = extract_render_world(authored, database, &system);
        require(cached.sections.size() == (time == 2.F ? 2U : 3U), "Unexpected mixed pose membership.");
        near(cached.bounds.min, full.bounds.min, "Mixed pose minimum differs.");
        near(cached.bounds.max, full.bounds.max, "Mixed pose maximum differs.");
    }
}

void importer(std::filesystem::path const& directory) {
    Json                      document{{"asset", {{"version", "2.0"}}},
                                       {"scenes", {{{"nodes", {0, 1}}}}},
                                       {"scene", 0},
                                       {"nodes", {{{"name", "Mesh"}, {"mesh", 0}, {"skin", 0}}, {{"name", "Joint"}}}},
                                       {"buffers", Json::array()},
                                       {"bufferViews", Json::array()},
                                       {"accessors", Json::array()},
                                       {"skins", {{{"joints", {1}}}}}};
    std::vector<std::uint8_t> bytes;
    auto                      accessor = [&](auto const& values, unsigned type, std::string_view shape, unsigned count) {
        while (bytes.size() % 4U) {
            bytes.push_back(0);
        }
        auto const  offset = bytes.size();
        auto const  input = std::as_bytes(std::span(values));
        auto const* first = reinterpret_cast<std::uint8_t const*>(input.data());
        bytes.insert(bytes.end(), first, first + input.size());
        auto const view = document["bufferViews"].size();
        document["bufferViews"].push_back({{"buffer", 0}, {"byteOffset", offset}, {"byteLength", input.size()}});
        auto const index = document["accessors"].size();
        document["accessors"].push_back({{"bufferView", view}, {"componentType", type}, {"type", shape}, {"count", count}});
        return index;
    };
    auto position = accessor(std::array<float, 9>{0, 0, 0, 1, 0, 0, 0, 1, 0}, 5126, "VEC3", 3);
    document["accessors"][position]["min"] = {0, 0, 0};
    document["accessors"][position]["max"] = {1, 1, 0};
    auto joints = accessor(std::array<std::uint8_t, 12>{}, 5121, "VEC4", 3);
    auto weights = accessor(std::array<float, 12>{.125F, .125F, .125F, .125F, .125F, .125F, .125F, .125F, .125F, .125F, .125F, .125F}, 5126,
                            "VEC4", 3);
    auto morph = accessor(std::array<float, 9>{1, 0, 0, 1, 0, 0, 1, 0, 0}, 5126, "VEC3", 3);
    auto times = accessor(std::array<float, 2>{0, 2}, 5126, "SCALAR", 2);
    document["accessors"][times]["min"] = {0};
    document["accessors"][times]["max"] = {2};
    auto translations = accessor(std::array<float, 6>{0, 0, 0, 0, 0, 4}, 5126, "VEC3", 2);
    auto morph_weights = accessor(std::array<float, 2>{0, 1}, 5126, "SCALAR", 2);
    document["meshes"] = {
        {{"primitives",
          {{{"attributes",
             {{"POSITION", position}, {"JOINTS_0", joints}, {"WEIGHTS_0", weights}, {"JOINTS_1", joints}, {"WEIGHTS_1", weights}}},
            {"targets", {{{"POSITION", morph}}}}}}}}};
    document["animations"] = {{{"samplers", {{{"input", times}, {"output", translations}}, {{"input", times}, {"output", morph_weights}}}},
                               {"channels",
                                {{{"sampler", 0}, {"target", {{"node", 1}, {"path", "translation"}}}},
                                 {{"sampler", 1}, {"target", {{"node", 0}, {"path", "weights"}}}}}}}};
    document["buffers"].push_back({{"uri", "animated.bin"}, {"byteLength", bytes.size()}});
    auto const path = directory / "animated.gltf";
    {
        std::ofstream stream(directory / "animated.bin", std::ios::binary);
        stream.write(reinterpret_cast<char const*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    {
        std::ofstream stream(path);
        stream << document.dump();
    }
    auto imported = load_gltf(path);
    require(imported.animation && imported.animation->clips.size() == 1 && imported.meshes[0]->skin_vertices[0].count == 8,
            "The glTF importer must preserve clips, skinning and influences beyond JOINTS_0.");
    AssetDatabase   database;
    auto            id = import_model_scene(database, path, imported);
    auto const&     graph = database.find(id)->get<SceneAsset>()->graph;
    AnimationSystem system;
    auto            first = extract_render_world(graph, database, &system);
    system.advance(1);
    auto next = extract_render_world(graph, database, &system);
    near(world_vertex(next.sections[0]), {.5F, 0, -2},
         "Imported animation must preserve left-handed coordinates, missing identity binds and morph-before-skin order.");
    require(next.sections[0].mesh->previous_pose_source.lock() == first.sections[0].mesh,
            "Imported clip evaluation must publish valid previous-pose provenance.");
    auto const player = system.playback().front().entity;
    auto const animation_id = system.playback().front().source;
    system.play(player, false);
    // Replace the on-disk translation output, then use the ordinary reimport
    // path. A live viewport must discard old pose history but keep its scrub.
    auto const  translation_view = document["accessors"][translations]["bufferView"].get<std::size_t>();
    auto const  translation_offset = document["bufferViews"][translation_view]["byteOffset"].get<std::size_t>();
    float const replacement = 8.F;
    std::memcpy(bytes.data() + translation_offset + 5U * sizeof(float), &replacement, sizeof(replacement));
    {
        std::ofstream stream(directory / "animated.bin", std::ios::binary);
        stream.write(reinterpret_cast<char const*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    auto refreshed = load_gltf(path);
    require(import_model_scene(database, path, refreshed, true) == id, "Animation reimport must preserve its Composition ID.");
    auto const& updated_graph = database.find(id)->get<SceneAsset>()->graph;
    auto        updated = extract_render_world(updated_graph, database, &system);
    auto const  playback = system.playback().front();
    require(playback.source == animation_id && !playback.playing && playback.time_seconds == 1.F,
            "Reimport must retain animation IDs and a compatible paused preview clock.");
    near(world_vertex(updated.sections[0]), {.5F, 0, -4}, "Reimport must evaluate the changed clip at the retained scrub time.");
    require(!updated.sections[0].mesh->previous_pose_valid && updated.sections[0].mesh->previous_pose_source.expired(),
            "Replacing a source animation must invalidate previous deformation history.");
}
} // namespace

TEST(SceneAnimation, Contracts) {
    tajs::test::TestDirectory temp;
    auto                      directory = temp.path();
    std::filesystem::create_directories(directory);
    interpolation();
    deformation();
    playback_and_codec(directory);
    catalog_indexes(directory);
    collapsed_poses();
    optical_and_material_tracks();
    importer(directory);
    std::cout << "Animation interpolation, deformation, playback, native storage, import and catalog-index checks passed.\n";
}
