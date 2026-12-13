#include "tests/native/scene/scene_fixture.h"
#include "tests/support/environment.h"
#include "engine/runtime/play_session.h"
#include "engine/scene/authoring.h"
#include "engine/scene/components.h"
#include "engine/scene/document.h"
#include "engine/scene/sky_bake_queue.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <future>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace {
using namespace tajs;
using test::require;
using Clock = std::chrono::steady_clock;

double milliseconds(Clock::time_point start) { return std::chrono::duration<double, std::milli>(Clock::now() - start).count(); }

scene::SkyBakeRequest request(float hour) {
    auto const celestial = scene::evaluate_sky_clock({.hours = hour});
    auto       moon = celestial.moon;
    moon.illuminance = celestial.moon_direct_illuminance;
    return {.texture = {},
            .parameters = {.cloud_coverage = .52F},
            .sun = celestial.sun,
            .state = {.moon = moon,
                      .elapsed_hours = celestial.elapsed_hours,
                      .night = assets::procedural_night_weight(celestial.sun.direction[1])},
            .celestial = celestial};
}

scene::SkyBakePublication settle(scene::SkyBakeQueue& queue, scene::SkyBakeRequest const& wanted) {
    auto const deadline = Clock::now() + std::chrono::seconds(12);
    while (Clock::now() < deadline) {
        auto result = queue.resolve(wanted);
        if (result.celestial == wanted.celestial && result.yaw_degrees == wanted.yaw_degrees &&
            result.world_to_environment == wanted.world_to_environment) {
            return result;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    throw std::runtime_error("The final queued clock request did not publish.");
}
} // namespace

TEST(SceneSkyBake, RotationsPublishWithTheMatchingImageOffThread) {
    auto const          caller = std::this_thread::get_id();
    scene::SkyBakeQueue queue([caller](scene::SkyBakeRequest const& sample, std::stop_token) {
        if (sample.yaw_degrees != 0 && caller == std::this_thread::get_id())
            throw std::runtime_error("Synchronous rotation");
        return std::make_shared<std::vector<std::uint8_t>>(1, static_cast<std::uint8_t>(sample.yaw_degrees));
    });
    auto                sample = request(12.F);
    auto                initial = queue.resolve(sample);
    sample.yaw_degrees = 45;
    auto held = queue.resolve(sample);
    EXPECT_EQ(held.encoded, initial.encoded);
    EXPECT_EQ(held.yaw_degrees, 0);
    sample.yaw_degrees = 90;
    auto final = settle(queue, sample);
    EXPECT_EQ(final.encoded->at(0), 90);
}

TEST(SceneSkyBake, CoalescesAndPublishesMatchingLightState) {
    constexpr float          first_scrub_hour = 12.125F;
    std::promise<void>       first_bake_started;
    std::shared_future<void> first_bake_can_finish;
    std::mutex               observation_mutex;
    std::vector<float>       baked_hours;
    scene::SkyBakeQueue      queue([&](scene::SkyBakeRequest const& sample, std::stop_token) {
        {
            std::lock_guard lock(observation_mutex);
            baked_hours.push_back(sample.celestial.hours);
        }
        if (sample.celestial.hours == first_scrub_hour) {
            first_bake_started.set_value();
            require(first_bake_can_finish.wait_for(std::chrono::seconds(12)) == std::future_status::ready,
                    "The test did not release its first background bake.");
        }
        return assets::procedural_sky_environment(sample.parameters, sample.sun, sample.state);
    });
    auto const               initial = request(12.F);
    auto const               midday = queue.resolve(initial);
    require(midday.encoded && midday.celestial == initial.celestial, "The seed sky and its directional light must agree.");
    auto stars = initial;
    stars.parameters.star_strength = 2.F;
    auto const stars_publication = queue.resolve(stars);
    {
        std::lock_guard lock(observation_mutex);
        require(stars_publication.encoded == midday.encoded && baked_hours == std::vector{12.F} && !queue.pending(),
                "A camera-only star edit must keep the published HDR without requesting another bake.");
    }
    auto const start = Clock::now();
    {
        // Destroying the promise also unblocks the worker if a check throws.
        std::promise<void> release_first_bake;
        first_bake_can_finish = release_first_bake.get_future().share();
        auto const worker_started = first_bake_started.get_future();
        auto const first = queue.resolve(request(first_scrub_hour));
        require(first.encoded == midday.encoded && worker_started.wait_for(std::chrono::seconds(12)) == std::future_status::ready,
                "A live edit must start a background bake and keep the last complete publication.");
        for (int step = 2; step <= 48; ++step) {
            auto const current = queue.resolve(request(12.F + static_cast<float>(step) / 8.F));
            require(current.encoded == midday.encoded && current.celestial == midday.celestial,
                    "Scrubbing must retain the paired HDR and light state while its current bake is in flight.");
        }
        EXPECT_EQ(queue.stats().queued_input_bytes, sizeof(scene::SkyBakeRequest));
        EXPECT_EQ(queue.stats().coalesced, 46U);
        release_first_bake.set_value();
    }
    auto const submit_ms = milliseconds(start);
    auto const latest = request(18.F);
    auto const dusk = settle(queue, latest);
    auto const stats = queue.stats();
    EXPECT_EQ(stats.queued_input_bytes, 0U);
    EXPECT_EQ(stats.last.outcome, core::BackgroundOutcome::Accepted);
    EXPECT_EQ(stats.last.input_bytes, sizeof(scene::SkyBakeRequest));
    std::cout << "Sky input bytes " << stats.last.input_bytes << ", wait/execution/completion age ns " << stats.last.wait.count() << "/"
              << stats.last.execution.count() << "/" << stats.last.completion_age.count() << '\n';
    require(dusk.encoded && dusk.celestial == latest.celestial && dusk.encoded != midday.encoded &&
                *dusk.encoded == *assets::procedural_sky_environment(latest.parameters, latest.sun, latest.state),
            "The last scrub must publish the exact synchronous bake and the paired directional light.");
    {
        std::lock_guard lock(observation_mutex);
        require(baked_hours == std::vector{12.F, first_scrub_hour, 18.F},
                "The worker must skip all superseded requests while the first bake is in flight.");
    }
    auto const settle_ms = milliseconds(start);
    static_cast<void>(queue.resolve(request(8.F)));
    auto const reverted = queue.resolve(latest);
    require(!queue.pending() && reverted.encoded == dusk.encoded,
            "Scrubbing back to the displayed state must retire the obsolete request.");
    std::cout << "48 warm requests submitted in " << submit_ms << " ms, final publication in " << settle_ms << " ms\n";
}

TEST(SceneSkyBake, ResetRejectsLateFailureAndActiveFailureCanBeRetried) {
    std::promise<void>  started;
    std::promise<void>  finish;
    auto                gate = finish.get_future().share();
    auto                begin = started.get_future();
    auto                image = std::make_shared<std::vector<std::uint8_t> const>(1U, 17U);
    unsigned            attempts = 0;
    bool                canceled = false;
    scene::SkyBakeQueue queue([&](scene::SkyBakeRequest const& value, std::stop_token stop) {
        if (value.celestial.hours == 14.F && stop.stop_possible()) {
            ++attempts;
            if (attempts == 1) {
                started.set_value();
                canceled = gate.wait_for(std::chrono::seconds(5)) == std::future_status::ready && stop.stop_requested();
                throw std::runtime_error("Canceled sky");
            }
            if (attempts == 2) {
                throw std::invalid_argument("Current sky failure");
            }
        }
        return image;
    });
    auto const          seed = request(12.F);
    auto const          wanted = request(14.F);
    queue.resolve(seed);
    queue.resolve(wanted);
    ASSERT_EQ(begin.wait_for(std::chrono::seconds(5)), std::future_status::ready);
    queue.reset();
    EXPECT_FALSE(queue.pending());
    queue.resolve(seed);
    queue.resolve(wanted);
    finish.set_value();
    EXPECT_THROW(settle(queue, wanted), std::invalid_argument);
    EXPECT_EQ(queue.stats().last.outcome, core::BackgroundOutcome::Failed);
    EXPECT_EQ(queue.resolve(seed).encoded, image);
    EXPECT_EQ(settle(queue, wanted).celestial, wanted.celestial);
    EXPECT_EQ(queue.stats().last.outcome, core::BackgroundOutcome::Accepted);
    EXPECT_TRUE(canceled);
    EXPECT_EQ(attempts, 3U);
}

TEST(SceneSkyBake, PlayStopCancelsDelayedBakeWithoutAdvancingTheSimulation) {
    using namespace std::chrono_literals;
    assets::AssetDatabase                 database;
    assets::ProceduralSkyParameters const recipe{.width = 32U, .height = 16U, .multiple_scattering = false};
    auto                                  image = assets::procedural_sky_environment(recipe);
    auto const          sky = database.create("Play sky", assets::EnvironmentTextureAsset{.encoded = *image, .sky = recipe});
    auto                level = scene::create_default_scene({});
    scene::EntityRecord entity{.name = "Sky", .id = scene::allocate_entity_id(level)};
    entity.components.environment =
        scene::Environment{.texture = sky, .sky_clock = scene::SkyClock{.hours = 12.F, .minutes_per_second = 60.F, .playing = true}};
    level.active_environment = level.insert(std::move(entity));
    std::promise<void> started;
    auto               begin = started.get_future();
    bool               canceled = false;
    {
        runtime::PlaySession delayed(level, database, {}, [&](scene::SkyBakeRequest const&, std::stop_token stop) {
            if (stop.stop_possible()) {
                started.set_value();
                std::mutex                  mutex;
                std::condition_variable_any wake;
                std::unique_lock            lock(mutex);
                wake.wait_for(lock, stop, 5s, [] { return false; });
                canceled = stop.stop_requested();
            }
            return image;
        });
        auto const           initial = delayed.world().environment.celestial;
        ASSERT_TRUE(initial);
        delayed.advance(20ms);
        ASSERT_EQ(begin.wait_for(5s), std::future_status::ready);
        delayed.advance(40ms);
        EXPECT_EQ(delayed.world().environment.celestial, initial);
        runtime::LevelSimulation serial(level, {}, {});
        serial.advance(60ms);
        EXPECT_EQ(scene::scene_environment(delayed.level()).sky_clock, scene::scene_environment(serial.level()).sky_clock);
        EXPECT_NE(scene::scene_environment(delayed.level()).sky_clock, scene::scene_environment(level).sky_clock);
    }
    EXPECT_TRUE(canceled);
}

TEST(SceneSkyBake, AuthoredClockAndDirectionalLights) {
    auto const dawn = scene::evaluate_sky_clock({.hours = 6.F});
    auto const noon = scene::evaluate_sky_clock({.hours = 12.F});
    auto const dusk = scene::evaluate_sky_clock({.hours = 18.F});
    auto const midnight = scene::evaluate_sky_clock({.hours = 0.F});
    require(dawn.sun.direction[0] > .99F && dusk.sun.direction[0] < -.99F && noon.sun.direction[1] > .8F &&
                midnight.sun.direction[1] < -.8F && midnight.sun_direct_illuminance == 0.F,
            "Equinox day must rise east, set west, and extinguish direct sunlight at midnight.");
    auto const utc_noon = scene::evaluate_sky_clock({.hours = 13.F, .utc_offset_hours = 1.F});
    require(utc_noon.sun == noon.sun && utc_noon.moon == noon.moon, "Equivalent civil hours and UTC offsets must evaluate the same sky.");
    // USNO Dates of Primary Phases of the Moon, 2026 Apr 2 02:12 and Apr 17 11:52 UTC.
    // https://aa.usno.navy.mil/calculated/moon/phases?year=2026
    auto const full = scene::evaluate_sky_clock({.date = 20260402U, .hours = 2.2F});
    auto const new_moon = scene::evaluate_sky_clock({.date = 20260417U, .hours = 11.F + 52.F / 60.F});
    require(full.moon_phase > .98F && new_moon.moon_phase < .02F && full.moon_direct_illuminance > new_moon.moon_direct_illuminance,
            "Independent lunar phase dates must match the illumination of the simulated moon.");

    scene::SkyClock const before_midnight{.date = 20240229U, .hours = 23.9375F};
    auto const            next = scene::advance_sky_clock(before_midnight, 7.5);
    require(next.date == 20240301U && next.hours == .0625F && scene::advance_sky_clock(next, -7.5) == before_midnight &&
                scene::evaluate_sky_clock(next).elapsed_hours - scene::evaluate_sky_clock(before_midnight).elapsed_hours == .125,
            "Leap-day stepping and playback must preserve continuous cloud time across midnight.");

    scene::SkyClock const final_date{.date = 21001231U, .hours = 23.5F, .playing = true};
    auto const            rounded_sample = scene::advance_sky_clock(final_date, 1e-8);
    auto const            endpoint = scene::advance_sky_clock(final_date, 60.0);
    require(rounded_sample == final_date && rounded_sample.playing,
            "An elapsed interval that rounds to the same displayed hour must leave playback running.");
    require(endpoint.date == final_date.date && endpoint.hours == std::nextafter(24.F, 0.F) && !endpoint.playing && final_date.playing,
            "Playback must stop on the final representable civil time while preserving the authored start.");
    auto const restart_at_end = scene::advance_sky_clock({.date = endpoint.date, .hours = endpoint.hours, .playing = true}, 0.0);
    require(restart_at_end == endpoint, "An authored clock already at the upper endpoint must stop without an elapsed interval.");

    assets::AssetDatabase                 assets;
    assets::ProceduralSkyParameters const recipe{.width = 32U, .height = 16U, .multiple_scattering = false};
    auto const sky = assets.create("Clock test sky",
                                   assets::EnvironmentTextureAsset{.encoded = *assets::procedural_sky_environment(recipe), .sky = recipe});
    auto       level = scene::create_default_scene({});
    auto const environment = scene::create_entity(level, assets, scene::EntityTemplate::Environment, {});
    auto const lamp = scene::create_entity(level, assets, scene::EntityTemplate::DirectionalLight, {});
    scene::assign_entity_environment_texture(level, assets, environment, sky);
    level.active_environment = environment;
    auto const lamp_light = [](auto const& world, scene::EntityId id) -> scene::EvaluatedLightProperties const& {
        auto const light = std::ranges::find(world.lights, id, &scene::EvaluatedLight::entity);
        require(light != world.lights.end(), "The authored directional must remain in the render world.");
        return light->properties;
    };
    auto const manual = scene::extract_render_world(level, assets);
    EXPECT_THROW(scene::apply_property_edit(level, {lamp, "environment.clock.enabled", "true"}), std::invalid_argument);
    scene::apply_property_edit(level, {environment, "environment.clock.enabled", "true"});
    scene::apply_property_edit(level, {environment, "environment.clock.date", "2026-04-02"});
    scene::apply_property_edit(level, {environment, "environment.clock.hours", "12"});
    auto const  encoded = tajs::test::scene_bytes(assets::new_asset_id(), "Clock test", level);
    auto        reopened = tajs::test::scene_from_bytes(encoded);
    auto const  expected = scene::extract_render_world(level, assets);
    auto const  restored = scene::extract_render_world(reopened, assets);
    auto const& sun = lamp_light(restored, level.active_sun);
    auto const& old_lamp = lamp_light(manual, lamp);
    auto const& new_lamp = lamp_light(restored, lamp);
    require(restored.environment.celestial && expected.environment.celestial == restored.environment.celestial &&
                *expected.environment.encoded == *restored.environment.encoded &&
                sun.direction.y == restored.environment.celestial->sun.direction[1] &&
                sun.intensity == restored.environment.celestial->sun_direct_illuminance && old_lamp.direction.x == new_lamp.direction.x &&
                old_lamp.direction.y == new_lamp.direction.y && old_lamp.direction.z == new_lamp.direction.z &&
                old_lamp.intensity == new_lamp.intensity,
            "Reopen must restore the exact sky and selected sun state while preserving other authored directionals.");
    scene::apply_property_edit(reopened, {level.active_sun, "visibility.visible", "false"});
    auto const hidden_sun = scene::extract_render_world(reopened, assets);
    require(hidden_sun.environment.celestial == restored.environment.celestial &&
                !std::ranges::contains(hidden_sun.lights, level.active_sun, &scene::EvaluatedLight::entity) &&
                hidden_sun.lights.size() + 1U == restored.lights.size(),
            "A hidden bound sun must keep the sky authored without replacing the disabled light with a synthetic sun.");
}
