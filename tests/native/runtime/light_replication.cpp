#include "engine/runtime/light_replication.h"

#include "engine/runtime/play_session.h"

#include <gtest/gtest.h>

#include <chrono>
#include <stdexcept>

namespace tajs::runtime {
namespace {
using namespace std::chrono_literals;

TEST(RuntimeLightReplication, TwoClientsRecoverFromAsymmetricLossAndReordering) {
    assets::AssetDatabase database;
    scene::SceneDocument  level;
    auto const            lamp = level.insert({.name = "Lamp", .components = {.light = scene::LightComponent{}}});
    auto const            authored = level.get<scene::LightComponent>(lamp);
    LightStreamId const   stream{assets::new_asset_id(), lamp, 1};
    PlaySession           server(level, database);
    PlaySession           first(level, database);
    PlaySession           second(level, database);
    LightAuthority        authority(server, stream);
    LightReplica          a(first, stream);
    LightReplica          b(second, stream);

    // The first update reaches A only. The last change reaches B only.
    server.set_light_intensity(lamp, 24.F);
    auto const early = authority.heartbeat();
    ASSERT_TRUE(a.receive(early));
    server.set_light_intensity(lamp, 72.F);
    auto const latest = authority.heartbeat();
    ASSERT_TRUE(b.receive(latest));
    EXPECT_FALSE(b.receive(early));
    EXPECT_FALSE(b.receive(latest));
    first.advance(0ms);
    second.advance(0ms);
    ASSERT_EQ(first.world().lights.size(), 1U);
    ASSERT_EQ(second.world().lights.size(), 1U);
    EXPECT_FLOAT_EQ(first.world().lights.front().properties.intensity, 24.F);
    EXPECT_FLOAT_EQ(second.world().lights.front().properties.intensity, 72.F);

    auto const revision = second.scene_revision();
    auto const retry = authority.heartbeat();
    ASSERT_TRUE(a.receive(retry));
    ASSERT_TRUE(b.receive(retry));
    EXPECT_FALSE(a.receive(latest));
    EXPECT_FALSE(b.receive(retry));
    first.advance(0ms);
    second.advance(0ms);
    EXPECT_FLOAT_EQ(first.world().lights.at(0).properties.intensity, 72.F);
    EXPECT_EQ(second.scene_revision(), revision);

    // A local edit has no upstream path and the next snapshot corrects it.
    first.set_light_intensity(lamp, 0.F);
    ASSERT_TRUE(a.receive(authority.heartbeat()));
    EXPECT_FLOAT_EQ(first.level().get<scene::LightComponent>(lamp).properties.intensity, 72.F);
    EXPECT_FLOAT_EQ(server.level().get<scene::LightComponent>(lamp).properties.intensity, 72.F);
    EXPECT_EQ(level.get<scene::LightComponent>(lamp), authored);
}

TEST(RuntimeLightReplication, ForeignSnapshotsDoNotConsumeTheNewEpisodeSequence) {
    assets::AssetDatabase database;
    scene::SceneDocument  level;
    auto const            lamp = level.insert({.name = "Lamp", .components = {.light = scene::LightComponent{}}});
    auto const            other = level.insert({.name = "Other", .components = {.light = scene::LightComponent{}}});
    PlaySession           server(level, database);
    PlaySession           client(level, database);
    auto const            root = assets::new_asset_id();
    LightStreamId const   stream{root, lamp, 2};
    LightReplica          replica(client, stream);
    server.set_light_intensity(lamp, 15.F);
    LightAuthority prior(server, {root, lamp, 1});
    (void)prior.heartbeat();
    EXPECT_FALSE(replica.receive(prior.heartbeat()));
    EXPECT_FALSE(replica.receive(LightAuthority(server, {assets::new_asset_id(), lamp, 2}).heartbeat()));
    EXPECT_FALSE(replica.receive(LightAuthority(server, {root, other, 2}).heartbeat()));
    EXPECT_EQ(client.level().get<scene::LightComponent>(lamp), level.get<scene::LightComponent>(lamp));
    auto const current = LightAuthority(server, stream).heartbeat();
    EXPECT_TRUE(replica.receive(current));
    EXPECT_FLOAT_EQ(client.level().get<scene::LightComponent>(lamp).properties.intensity, 15.F);
    // The same entity ID cannot transfer candela to a replacement sun in lux.
    level.patch<scene::LightComponent>(lamp, [](auto& light) { light.kind = scene::LightKind::Directional; });
    PlaySession changed(level, database);
    EXPECT_FALSE(LightReplica(changed, stream).receive(current));
    EXPECT_THROW((void)LightAuthority(server, {root, lamp, 0}), std::invalid_argument);
    EXPECT_THROW((void)LightReplica(client, {root, 0, 2}), std::invalid_argument);
    EXPECT_THROW((void)LightReplica(client, {{}, lamp, 2}), std::invalid_argument);
}
} // namespace
} // namespace tajs::runtime
