#include "engine/runtime/play_replay.h"

#include "engine/assets/native_asset_codec.h"
#include "engine/renderer/frame/renderer.h"
#include "engine/scene/authoring.h"
#include "tests/support/graphics.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <random>
#include <stdexcept>
#include <utility>

namespace tajs::runtime {
namespace {
// A self-contained Scene referencing only immutable, versioned engine content.
struct Route {
    assets::AssetDatabase catalog;
    PlayRecording         tape;

    Route() {
        auto       level = scene::create_default_scene(scene::Camera{.position = {0, 0, -4}});
        auto const sun = level.entities()[1];
        scene::create_entity(level, catalog, scene::EntityTemplate::Sphere, {});
        tape.scene = catalog.create_with_id({0x1234, 0x5678}, "Replay", assets::SceneAsset{std::move(level)});
        tape.source_sha256 = digest();
        tape.seed = 12345;
        tape.ticks = 24;
        std::mt19937 random(tape.seed);
        float const  delta = 2.F + static_cast<float>(random() % 5U);

        using enum core::InputType;
        auto input = [&](std::uint64_t tick, core::InputEvent const& event) { tape.commands.push_back({tick, RecordedControl{event}}); };
        input(1, {.type = KeyDown, .key = 'W'});
        input(2, {.type = PointerDown, .position = {5, 5}, .button = core::PointerButton::Right});
        input(2, {.type = PointerMove, .position = {5 + delta, 5}});
        input(3, {.type = PointerUp, .button = core::PointerButton::Right});
        input(5, {.type = KeyUp, .key = 'W'});
        tape.commands.push_back({10, RecordedLight{sun, 0.F}});
        tape.commands.push_back({15, RecordedLight{sun, 10.F}});
    }

    std::string digest() const {
        auto const source = assets::encode_native_asset(*catalog.find(tape.scene), {});
        return assets::hash_asset_bytes({reinterpret_cast<std::uint8_t const*>(source.data()), source.size()});
    }

    ReplayResult run(ReplayObserver const& observer = {}) const { return replay_play_session(tape, catalog, digest(), observer); }
};

TEST(RuntimePlayReplay, FixedTicksIgnoreSkippedDroppedAndLatePresentation) {
    Route      route;
    auto const every = route.run([](FixedTick const& tick, scene::RenderWorldSnapshot const& world) {
        EXPECT_EQ(tick.step, std::chrono::milliseconds{20});
        EXPECT_GT(world.camera.position.z, -4.F);
        if (tick.index >= 2U) {
            EXPECT_GT(world.camera.yaw, 0.F);
        }
        EXPECT_EQ(world.lights.size(), 1U);
        if (!world.lights.empty()) {
            float const expected = tick.index < 10 ? scene::default_directional_intensity : tick.index < 15 ? 0.F : 10.F;
            EXPECT_FLOAT_EQ(world.lights.front().properties.intensity, expected);
        }
        return ReplayPresentation::Completed;
    });
    Route      independent;
    auto const sparse = independent.run([](FixedTick const& tick, scene::RenderWorldSnapshot const&) {
        if (tick.index == 2) {
            return ReplayPresentation::Dropped;
        }
        if (tick.index == 10) {
            return ReplayPresentation::Late;
        }
        return tick.index % 3U == 0 ? ReplayPresentation::Completed : ReplayPresentation::Skipped;
    });

    ASSERT_EQ(every.checkpoints.size(), 24U);
    EXPECT_EQ(every.completed, 24U);
    EXPECT_EQ(sparse.completed, 8U);
    EXPECT_EQ(sparse.dropped, 1U);
    EXPECT_EQ(sparse.late, 1U);
    EXPECT_EQ(every.checkpoints, sparse.checkpoints);
    EXPECT_FALSE(first_divergence(every, sparse));
    EXPECT_EQ(every.checkpoints.at(3), every.checkpoints.at(8));
    EXPECT_NE(every.checkpoints.at(8), every.checkpoints.at(9));
}

TEST(RuntimePlayReplay, ReportsFirstDivergentTickAndComponent) {
    Route      route;
    auto const baseline = route.run();
    auto&      turn = std::get<RecordedControl>(route.tape.commands.at(2).action);
    auto const saved = turn.position;
    turn.position.x += 8.F;
    auto difference = first_divergence(baseline, route.run());
    ASSERT_TRUE(difference);
    EXPECT_EQ(difference->tick, 2U);
    // Movement uses the new yaw on this tick, so position is the first changed checkpoint field.
    EXPECT_EQ(difference->component, "position");
    turn.position = saved;
    std::get<RecordedLight>(route.tape.commands.at(5).action).intensity = 5.F;
    difference = first_divergence(baseline, route.run());
    ASSERT_TRUE(difference);
    EXPECT_EQ(difference->tick, 10U);
    EXPECT_EQ(difference->component, "lights");
}

TEST(RuntimePlayReplay, RejectsIncompatibleSourcesAndSchedulesBeforePresentation) {
    Route    route;
    unsigned observed = 0;
    auto     run = [&] {
        return route.run([&](FixedTick const&, scene::RenderWorldSnapshot const&) {
            ++observed;
            return ReplayPresentation::Completed;
        });
    };
    route.tape.commands.front().tick = 0;
    EXPECT_THROW(static_cast<void>(run()), std::invalid_argument);
    route.tape.commands.front().tick = 3;
    EXPECT_THROW(static_cast<void>(run()), std::invalid_argument);
    route.tape.commands.front().tick = 1;
    route.tape.ticks = 14;
    EXPECT_THROW(static_cast<void>(run()), std::invalid_argument);
    route.tape.ticks = 24;
    route.catalog.rename(route.tape.scene, "Changed");
    EXPECT_THROW(static_cast<void>(run()), std::invalid_argument);
    EXPECT_EQ(observed, 0U);
}

TEST(RuntimePlayReplayGpu, LinearCapturesFollowRecordedSunEdit) {
    Route              route;
    auto const         baseline = route.run();
    graphics::Device   device(test::validation());
    renderer::Renderer viewer(device, test::shader_assets());
    viewer.resize(96, 64);
    renderer::FrameOptions frame;
    frame.technique = renderer::Technique::Off;
    frame.ambient_occlusion = false;
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;

    std::vector<double> red;
    auto const          replay = route.run([&](FixedTick const& tick, scene::RenderWorldSnapshot const& world) {
        if (tick.index != 9 && tick.index != 10 && tick.index != 15) {
            return ReplayPresentation::Skipped;
        }
        viewer.set_world(world, false);
        viewer.draw(world.camera, frame);
        auto const image = viewer.capture_linear(renderer::Output::Lighting);
        EXPECT_EQ(image.pixels.size(), 96U * 64U * 4U);
        double total = 0;
        for (std::size_t i = 0; i < image.pixels.size(); i += 4U) {
            total += image.pixels[i];
        }
        EXPECT_TRUE(std::isfinite(total));
        red.push_back(total);
        return ReplayPresentation::Completed;
    });
    EXPECT_FALSE(first_divergence(baseline, replay));
    ASSERT_EQ(red.size(), 3U);
    EXPECT_GT(red[0], red[1]);
    EXPECT_GT(red[2], red[0]);
    EXPECT_EQ(replay.completed, 3U);
    EXPECT_EQ(replay.dropped, 0U);
    EXPECT_EQ(replay.late, 0U);
}
} // namespace
} // namespace tajs::runtime
