#include "tests/native/scene/scene_fixture.h"
#include "tests/support/environment.h"
#include "engine/runtime/play_session.h"
#include "engine/scene/authoring.h"
#include "engine/scene/components.h"
#include "engine/scene/document.h"
#include "engine/scene/render_world.h"
#include "engine/renderer/emitters/lights.h"
#include "engine/renderer/shadows/local_shadow_maps.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <stdexcept>

namespace {
using namespace tajs;
using test::require;

TEST(SceneCelestialLighting, AreaLightApertureAndPersistence) {
    assets::AssetDatabase database;
    auto                  level = scene::create_default_scene({});
    auto const            lamp = scene::create_entity(level, database, scene::EntityTemplate::AreaLight, {0, 3, 0});
    scene::apply_property_edit(level, {lamp, "light.width", "400 cm"});
    scene::apply_property_edit(level, {lamp, "light.height", "2 m"});
    scene::apply_property_edit(level, {lamp, "light.intensity", "90"});
    EXPECT_THROW(scene::apply_property_edit(level, {lamp, "light.height", "0"}), std::invalid_argument);
    EXPECT_THROW(scene::apply_property_edit(level, {lamp, "light.outer_angle", "91"}), std::invalid_argument);
    for (bool dense : {false, true})
        for (bool ellipse : {false, true}) {
            scene::apply_property_edit(level, {lamp, "light.aperture", dense ? "dense" : "fast"});
            scene::apply_property_edit(level, {lamp, "light.outer_angle", "90"});
            if (ellipse) {
                scene::apply_property_edit(level, {lamp, "light.outer_angle", "45"});
            }
            scene::apply_property_edit(level, {lamp, "light.shape", ellipse ? "ellipse" : "rectangle"});
            auto const encoded = test::scene_bytes(assets::new_asset_id(), "Area", level);
            auto const restored = test::scene_from_bytes(encoded);
            auto const world = scene::extract_render_world(restored, database);
            auto       rows = renderer::build_lights(world);
            float      sum = 0;
            unsigned   count = 0;
            float      xx = 0, zz = 0;
            for (std::size_t i = 0; i < world.lights.size(); ++i) {
                if (world.lights[i].entity != lamp) {
                    continue;
                }
                auto const& row = rows.at(i);
                EXPECT_EQ(row.kind, 3U);
                EXPECT_NEAR(row.inner_cosine, ellipse ? 1.F : 0.F, .0001F);
                EXPECT_EQ(row.shadows, 1U);
                EXPECT_NEAR(row.position.y, 3.F, .0001F);
                EXPECT_NEAR(row.direction.y, -1.F, .0001F);
                sum += row.radiance.x;
                xx += row.position.x * row.position.x * row.radiance.x;
                zz += row.position.z * row.position.z * row.radiance.x;
                ++count;
            }
            EXPECT_EQ(count, dense ? (ellipse ? 60U : 64U) : (ellipse ? 8U : 9U));
            EXPECT_NEAR(sum, 90.F, .001F);
            EXPECT_NEAR(xx, ellipse ? 90.F : 120.F, .001F);
            EXPECT_NEAR(zz, ellipse ? 22.5F : 30.F, .001F);

            std::erase_if(rows, [](auto const& light) { return light.kind != 3U; });
            if (dense && !ellipse) {
                // Normalize the rotated 4 x 2 m rectangle to [-1,1]^2.
                // All monomials through degree 14 have a separable integral.
                for (unsigned i = 0; i <= 14; ++i)
                    for (unsigned j = 0; i + j <= 14; ++j) {
                        double moment = 0;
                        for (auto const& sample : rows)
                            moment += sample.radiance.x / 90. * std::pow(sample.position.x / 2., int(i)) *
                                      std::pow(double(sample.position.z), int(j));
                        double expected = (i % 2 || j % 2) ? 0. : 1. / ((i + 1) * (j + 1));
                        EXPECT_NEAR(moment, expected, 1e-6) << i << " " << j;
                    }
            }
            auto& point = rows.emplace_back();
            point.kind = 1U;
            point.shadows = 1U;
            EXPECT_EQ(renderer::plan_local_shadow_matrices(rows, 80, nullptr).size(), count + 6U);
            EXPECT_EQ(point.shadow_slice, count);
            EXPECT_EQ(renderer::shadow_atlas_coverage(rows).shared, 0U);
            EXPECT_EQ(renderer::shadow_atlas_coverage(rows).unmapped, 0U);
            EXPECT_EQ(renderer::plan_local_shadow_matrices(rows, 7, nullptr).size(), 7U);
            EXPECT_EQ(point.shadow_slice, 1U);
            EXPECT_EQ(renderer::shadow_atlas_coverage(rows).shared, count);
            EXPECT_EQ(renderer::shadow_atlas_coverage(rows).unmapped, 0U);
            for (unsigned i = 0; i < count; ++i) {
                EXPECT_EQ(rows[i].shadow_slice, 0U);
            }
            EXPECT_EQ(renderer::plan_local_shadow_matrices(rows, 6, nullptr).size(), 6U);
            EXPECT_EQ(point.shadow_slice, 0U);
            EXPECT_EQ(renderer::shadow_atlas_coverage(rows).shared, 0U);
            EXPECT_EQ(renderer::shadow_atlas_coverage(rows).unmapped, count);
            EXPECT_EQ(rows.front().shadow_slice, renderer::no_local_shadow_slice);
            EXPECT_EQ(rows.front().shadows, 1U);
        }
}

void verify_celestial_lights(scene::RenderWorldSnapshot const& world) {
    ASSERT_TRUE(world.environment.celestial);
    auto const& sky = *world.environment.celestial;
    EXPECT_FALSE(world.environment.encoded);
    auto verify = [&](scene::CelestialBody body, assets::ProceduralSkySun const& source, float illuminance) {
        auto const count = std::ranges::count(world.lights, body, &scene::EvaluatedLight::celestial);
        EXPECT_EQ(count, illuminance > 0 ? 1 : 0);
        if (!count)
            return;
        auto const& light = *std::ranges::find(world.lights, body, &scene::EvaluatedLight::celestial);
        EXPECT_EQ(light.kind, scene::LightKind::Directional);
        EXPECT_EQ(light.entity, 0U);
        EXPECT_TRUE(light.properties.shadows);
        EXPECT_FLOAT_EQ(light.properties.intensity, illuminance);
        EXPECT_FLOAT_EQ(light.properties.direction.x, source.direction[0]);
        EXPECT_FLOAT_EQ(light.properties.direction.y, source.direction[1]);
        EXPECT_FLOAT_EQ(light.properties.direction.z, source.direction[2]);
    };
    verify(scene::CelestialBody::Sun, sky.sun, sky.sun_direct_illuminance);
    verify(scene::CelestialBody::Moon, sky.moon, sky.moon_direct_illuminance);
    if (sky.sun_direct_illuminance > 0 || sky.moon_direct_illuminance > 0) {
        ASSERT_FALSE(world.lights.empty());
        EXPECT_FLOAT_EQ(world.lights.front().properties.intensity, std::max(sky.sun_direct_illuminance, sky.moon_direct_illuminance));
    }
}

TEST(SceneCelestialLighting, EnvironmentAndDirectionalAreIndependent) {
    assets::AssetDatabase database;
    scene::SceneDocument  level;
    auto const            environment = scene::create_entity(level, database, scene::EntityTemplate::Environment, {});
    auto const            alone = scene::extract_render_world(level, database);
    verify_celestial_lights(alone);
    auto const lamp = scene::create_entity(level, database, scene::EntityTemplate::DirectionalLight, {});
    auto const both = scene::extract_render_world(level, database);
    EXPECT_EQ(both.environment, alone.environment);
    EXPECT_EQ(both.lights.size(), alone.lights.size() + 1U);
    scene::apply_property_edit(level, {lamp, "light.intensity", "15"});
    scene::apply_property_edit(level, {lamp, "transform.rotation.x", "65"});
    auto const changed = scene::extract_render_world(level, database);
    EXPECT_EQ(changed.environment, alone.environment);
    verify_celestial_lights(changed);
    scene::apply_property_edit(level, {environment, "environment.clock.enabled", "false"});
    auto const fixed = scene::extract_render_world(level, database);
    verify_celestial_lights(fixed);
    ASSERT_TRUE(fixed.environment.celestial);
    EXPECT_EQ(fixed.environment.celestial->clock.hours, 12.F);
    scene::apply_property_edit(level, {environment, "environment.yaw", "80"});
    auto const rotated = scene::extract_render_world(level, database);
    verify_celestial_lights(rotated);
    EXPECT_NE(rotated.environment.celestial->sun.direction, fixed.environment.celestial->sun.direction);
    for (auto const mode : {"solid_color", "none"}) {
        scene::apply_property_edit(level, {environment, "environment.source", mode});
        auto const plain = scene::extract_render_world(level, database);
        EXPECT_FALSE(plain.environment.celestial);
        EXPECT_FALSE(plain.environment.sky);
        ASSERT_EQ(plain.lights.size(), 1U);
        EXPECT_EQ(plain.lights.front().entity, lamp);
        EXPECT_FLOAT_EQ(plain.lights.front().properties.intensity, 15.F);
    }
}

TEST(SceneCelestialLighting, ClockTransitionsReplaceOnlyCelestialLights) {
    assets::AssetDatabase database;
    scene::SceneDocument  level;
    auto const            environment = scene::create_entity(level, database, scene::EntityTemplate::Environment, {});
    auto const            lamp = scene::create_entity(level, database, scene::EntityTemplate::DirectionalLight, {});
    auto const            point = scene::create_entity(level, database, scene::EntityTemplate::PointLight, {});
    auto                  world = scene::extract_render_world(level, database);
    for (auto const hour : {0.F, 6.F, 12.F, 18.F, 23.F, 0.F, 12.F}) {
        scene::SkyClock clock{.date = 20260402U, .hours = hour};
        level.patch<scene::Environment>(environment, [clock](auto& value) { value.sky_clock = clock; });
        scene::update_sky_clock(world, clock);
        auto const fresh = scene::extract_render_world(level, database);
        EXPECT_EQ(world.environment, fresh.environment);
        verify_celestial_lights(world);
        ASSERT_EQ(world.lights.size(), fresh.lights.size());
        ASSERT_GE(world.lights.size(), 2U);
        EXPECT_EQ(world.lights[world.lights.size() - 2].entity, lamp);
        EXPECT_EQ(world.lights.back().entity, point);
    }
}

TEST(SceneCelestialLighting, EveryPlayTickMatchesFreshExtraction) {
    using namespace std::chrono_literals;
    assets::AssetDatabase database;
    auto                  level = scene::create_default_scene({});
    auto const            lamp = level.entities()[1];
    auto const            environment = scene::create_entity(level, database, scene::EntityTemplate::Environment, {});
    level.patch<scene::Environment>(environment, [](auto& e) {
        e.sky_clock = scene::SkyClock{.date = 20260402U, .hours = 0.F, .minutes_per_second = 60.F, .playing = true};
        e.yaw_degrees = 42.F;
    });
    runtime::PlaySession play(level, database);
    verify_celestial_lights(play.world());
    ASSERT_FALSE(play.world().lights.empty());
    EXPECT_EQ(play.world().lights.front().celestial, scene::CelestialBody::Moon);
    auto const start = play.world().environment.celestial;
    for (int tick = 0; tick < 5; ++tick) {
        if (tick == 2)
            play.set_light_intensity(lamp, 7.F);
        play.advance(20ms);
        auto const expected = scene::extract_render_world(play.level(), database);
        EXPECT_EQ(expected.environment, play.world().environment);
        EXPECT_EQ(expected.lights.size(), play.world().lights.size());
        verify_celestial_lights(play.world());
        EXPECT_NE(play.world().environment.celestial, start);
    }
    EXPECT_EQ(scene::scene_environment(level).sky_clock->hours, 0.F);
}

TEST(SceneCelestialLighting, AuthoredClockAndDirectionalLights) {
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
    auto const sky = assets.create("Clock test sky", assets::EnvironmentTextureAsset{.encoded = {}, .sky = recipe});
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
    auto const encoded = tajs::test::scene_bytes(assets::new_asset_id(), "Clock test", level);
    auto       reopened = tajs::test::scene_from_bytes(encoded);
    auto const expected = scene::extract_render_world(level, assets);
    auto const restored = scene::extract_render_world(reopened, assets);
    verify_celestial_lights(restored);
    auto const& old_lamp = lamp_light(manual, lamp);
    auto const& new_lamp = lamp_light(restored, lamp);
    require(expected.environment == restored.environment && old_lamp.direction.x == new_lamp.direction.x &&
                old_lamp.direction.y == new_lamp.direction.y && old_lamp.direction.z == new_lamp.direction.z &&
                old_lamp.intensity == new_lamp.intensity,
            "Reopen must restore the exact sky and preserve independent authored directionals.");
    scene::apply_property_edit(reopened, {lamp, "visibility.visible", "false"});
    auto const hidden_lamp = scene::extract_render_world(reopened, assets);
    require(hidden_lamp.environment == restored.environment &&
                !std::ranges::contains(hidden_lamp.lights, lamp, &scene::EvaluatedLight::entity) &&
                hidden_lamp.lights.size() + 1U == restored.lights.size(),
            "Hiding the independent lamp must preserve the authored sky and its directional lighting.");
    verify_celestial_lights(hidden_lamp);
}
} // namespace
