#include "engine/runtime/level_simulation.h"

#include "engine/scene/render_world.h"

#include <gtest/gtest.h>

#include <cmath>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace tajs::runtime {
namespace {
using namespace std::chrono_literals;

scene::EntityId add_environment(scene::SceneDocument& level, scene::SkyClock clock, assets::AssetId texture = {}) {
    scene::EntityRecord entity{.name = "Sky", .id = scene::allocate_entity_id(level)};
    entity.components.environment = scene::Environment{.texture = texture, .sky_clock = clock};
    return level.insert(std::move(entity));
}

scene::SkyClock const& active_clock(scene::SceneDocument const& level) {
    return level.get<scene::Environment>(level.active_environment).sky_clock.value();
}

TEST(RuntimeLevelSimulation, ReplaysSkyAcrossFrameCadences) {
    assets::AssetDatabase                 assets;
    assets::ProceduralSkyParameters const recipe{.width = 32, .height = 16, .multiple_scattering = false};
    auto const sky = assets.create("Runtime sky",
                                   assets::EnvironmentTextureAsset{.encoded = *assets::procedural_sky_environment(recipe), .sky = recipe});
    scene::SkyClock const authored_clock{.date = 20240229, .hours = 23.9375F, .minutes_per_second = 187.5F, .playing = true};
    auto                  authored = scene::create_default_scene();
    authored.active_environment = add_environment(authored, authored_clock, sky);

    std::vector<scene::CelestialSky> regular_samples;
    std::vector<scene::CelestialSky> uneven_samples;
    auto const                       record_sky = [](auto& samples) {
        return [&samples](scene::SceneDocument const& level, FixedTick const&) {
            samples.push_back(scene::evaluate_sky_clock(active_clock(level)));
        };
    };
    LevelSimulation regular(authored, {}, {.fixed = {record_sky(regular_samples)}});
    LevelSimulation uneven(authored, {}, {.fixed = {record_sky(uneven_samples)}});
    for (int tick = 0; tick < 8; ++tick) {
        regular.advance(20ms);
    }
    for (auto elapsed : {7ms, 48ms, 1ms, 104ms}) {
        uneven.advance(elapsed);
    }

    ASSERT_EQ(regular_samples.size(), 8U);
    EXPECT_EQ(regular_samples, uneven_samples);
    EXPECT_EQ(regular_samples.front().date, 20240301U);
    EXPECT_EQ(regular_samples.front().hours, 0.F);
    EXPECT_EQ(regular_samples.back().hours, 0.4375F);
    EXPECT_NE(regular_samples.front().sun.direction, regular_samples.back().sun.direction);
    EXPECT_NE(regular_samples.front().moon.direction, regular_samples.back().moon.direction);

    auto const first_view = scene::extract_render_world(regular.level(), assets);
    auto const second_view = scene::extract_render_world(regular.level(), assets);
    auto const replay_view = scene::extract_render_world(uneven.level(), assets);
    ASSERT_TRUE(first_view.environment.celestial);
    EXPECT_EQ(first_view.environment.celestial, second_view.environment.celestial);
    EXPECT_EQ(first_view.environment.celestial, replay_view.environment.celestial);
    EXPECT_EQ(first_view.environment.celestial->date, 20240301U);
    EXPECT_EQ(first_view.environment.celestial->hours, 0.4375F);
    EXPECT_EQ(active_clock(authored), authored_clock);
}

TEST(RuntimeLevelSimulation, OrdersSystemsAndCarriesFixedTimeForward) {
    auto                      level = scene::create_default_scene();
    auto const                camera = level.active_camera;
    std::string               order;
    std::vector<VariableTick> frames;
    auto const                move_camera = [&](scene::SceneDocument& live, FixedTick const& tick) {
        order += 'A';
        EXPECT_EQ(tick.step, 10ms);
        live.patch<scene::TransformComponent>(camera, [&](auto& transform) { transform.position.x = static_cast<float>(tick.index); });
    };
    auto const observe_move = [&](scene::SceneDocument const& live, FixedTick const& tick) {
        order += 'B';
        EXPECT_EQ(live.get<scene::TransformComponent>(camera).position.x, static_cast<float>(tick.index));
    };
    auto const observe_frame = [&](scene::SceneDocument const& live, VariableTick const& tick) {
        order += 'V';
        frames.push_back(tick);
        if (tick.completed_fixed_ticks != 0) {
            EXPECT_EQ(live.get<scene::TransformComponent>(camera).position.x, static_cast<float>(tick.completed_fixed_ticks));
        }
    };
    auto const      end_frame = [&](scene::SceneDocument const&, VariableTick const&) { order += 'W'; };
    LevelSimulation simulation(std::move(level), {.fixed_step = 10ms, .max_fixed_ticks_per_frame = 2},
                               {.fixed = {move_camera, observe_move}, .variable = {observe_frame, end_frame}});

    simulation.advance(2ms);
    simulation.advance(36ms);
    simulation.advance(0ms);
    simulation.advance(2ms);
    EXPECT_EQ(order, "VWABABVWABVWABVW");
    ASSERT_EQ(frames.size(), 4U);
    EXPECT_EQ(frames[0].completed_fixed_ticks, 0U);
    EXPECT_EQ(frames[1].elapsed, 36ms);
    EXPECT_EQ(frames[1].pending_fixed_time, 18ms);
    EXPECT_EQ(frames[1].completed_fixed_ticks, 2U);
    EXPECT_EQ(frames[2].elapsed, 0ms);
    EXPECT_EQ(frames[2].pending_fixed_time, 8ms);
    EXPECT_EQ(frames[3].pending_fixed_time, 0ms);
    EXPECT_EQ(frames[3].completed_fixed_ticks, 4U);
}

TEST(RuntimeLevelSimulation, AccumulatesSmallStepsAndRebasesWhenLiveClockChanges) {
    scene::SceneDocument  level;
    scene::SkyClock const initial{.hours = 23.F, .minutes_per_second = 0.001F, .playing = true};
    auto const            first = add_environment(level, initial);
    auto const            second = add_environment(level, {.hours = 6.F, .minutes_per_second = 60.F, .playing = false});
    level.active_environment = first;
    LevelSimulation simulation(
        std::move(level), {},
        {.fixed = {[=](scene::SceneDocument& live, FixedTick const& tick) {
             if (tick.index == 9) {
                 live.active_environment = second;
             } else if (tick.index == 10) {
                 live.patch<scene::Environment>(second, [](auto& environment) { environment.sky_clock->playing = true; });
             } else if (tick.index == 11) {
                 live.patch<scene::Environment>(second, [](auto& environment) { environment.sky_clock->hours = 12.F; });
             }
         }}});
    simulation.advance(20ms);
    EXPECT_EQ(active_clock(simulation.level()), initial);
    simulation.advance(140ms);
    EXPECT_EQ(active_clock(simulation.level()).date, initial.date);
    EXPECT_EQ(active_clock(simulation.level()).hours, std::nextafter(initial.hours, 24.F));
    simulation.advance(20ms);
    EXPECT_EQ(simulation.level().active_environment, second);
    auto const first_clock = simulation.level().get<scene::Environment>(first).sky_clock;
    simulation.advance(20ms);
    EXPECT_EQ(active_clock(simulation.level()).hours, 6.F);
    simulation.advance(40ms);
    EXPECT_FLOAT_EQ(active_clock(simulation.level()).hours, 12.02F);
    EXPECT_EQ(simulation.level().get<scene::Environment>(first).sky_clock, first_clock);
}

TEST(RuntimeLevelSimulation, RejectsEmptySystemsBeforeAdvancing) {
    EXPECT_THROW(LevelSimulation(scene::SceneDocument{}, {}, {.fixed = {TickSystems::Fixed{}}}), std::invalid_argument);
    EXPECT_THROW(LevelSimulation(scene::SceneDocument{}, {}, {.variable = {TickSystems::Variable{}}}), std::invalid_argument);
}

TEST(RuntimeLevelSimulation, FaultedSystemCannotReplayPartialWrites) {
    scene::SceneDocument level;
    level.active_environment = add_environment(level, {.minutes_per_second = 60.F, .playing = true});
    bool       presented = false;
    auto const fail_after_write = [](scene::SceneDocument& live, FixedTick const&) {
        live.patch<scene::NameComponent>(live.active_environment, [](auto& name) { name.value = "Changed before failure"; });
        throw std::runtime_error("Failed tick");
    };
    LevelSimulation simulation(
        std::move(level), {},
        {.fixed = {fail_after_write}, .variable = {[&](scene::SceneDocument const&, VariableTick const&) { presented = true; }}});
    EXPECT_THROW(simulation.advance(-1ms), std::invalid_argument);
    EXPECT_THROW(simulation.advance(20ms), std::runtime_error);
    EXPECT_THROW(simulation.advance(0ms), std::logic_error);
    EXPECT_FLOAT_EQ(active_clock(simulation.level()).hours, 12.02F);
    EXPECT_EQ(simulation.level().get<scene::NameComponent>(simulation.level().active_environment).value, "Changed before failure");
    EXPECT_FALSE(presented);
}
} // namespace
} // namespace tajs::runtime
