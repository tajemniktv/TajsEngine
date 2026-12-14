#include "tests/native/assets/sky_reference.h"
#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"
#include "engine/platform/png.h"
#include "engine/scene/authoring.h"
#include "engine/scene/world_cells.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <numbers>

namespace {
using namespace tajs;
using test::require;
using Clock = std::chrono::steady_clock;

double milliseconds(Clock::time_point start) { return std::chrono::duration<double, std::milli>(Clock::now() - start).count(); }

struct OutdoorFixture {
    assets::AssetDatabase           assets;
    scene::SceneDocument            level = scene::create_default_scene({.position = {0, 3, 0}, .pitch = -.045F, .far_distance_m = 5000});
    assets::AssetId                 sky;
    scene::EntityId                 near_object = 0, far_object = 0, ground = 0;
    assets::ProceduralSkyParameters recipe;

    OutdoorFixture() {
        // Measure the Environment alone. The default Scene also has an independent lamp.
        scene::remove_entity(level, level.entities()[1]);
        recipe.cloud_coverage = .52F;
        update_sky();
        auto const environment = scene::create_entity(level, assets, scene::EntityTemplate::Environment, {});
        level.active_environment = environment;
        scene::assign_entity_environment_texture(level, assets, environment, sky);
        level.patch<scene::Environment>(environment, [&](auto& value) { value.sky_clock = scene::SkyClock{}; });
        // The small column provides a near receiver while the distant ridge
        // subtends a similar solid angle. Both cast shadows onto ordinary terrain.
        near_object = box({-3.5F, 1.0F, 13}, {2, 2, 2});
        far_object = box({315, 14, 2200}, {300, 235, 320});
        ground = scene::create_entity(level, assets, scene::EntityTemplate::Terrain, {0, -0.5F, 100});
        set_surface(far_object, "Dark ridge", {.12F, .10F, .085F});
        set_surface(ground, "Meadow", {.22F, .30F, .17F});
        level.patch<scene::TransformComponent>(
            ground, [&](auto& transform) { DirectX::XMStoreFloat4x4(&transform.local_basis, DirectX::XMMatrixScaling(18, 1, 23)); });
    }

    void set_surface(scene::EntityId entity, std::string name, DirectX::XMFLOAT3 color) {
        assets::MaterialAsset surface{};
        surface.surface.base_color = color;
        surface.surface.roughness = .9F;
        auto const  material = assets.create(std::move(name), std::move(surface));
        auto const* mesh = scene::entity_mesh(level, assets, entity);
        auto const  slot = mesh->slots.front().identifier();
        scene::set_material_slot(level, entity, slot, material);
    }

    scene::EntityId box(DirectX::XMFLOAT3 position, DirectX::XMFLOAT3 scale) {
        auto const id = scene::create_entity(level, assets, scene::EntityTemplate::Box, position);
        level.patch<scene::TransformComponent>(id, [&](auto& transform) {
            DirectX::XMStoreFloat4x4(&transform.local_basis, DirectX::XMMatrixScaling(scale.x, scale.y, scale.z));
        });
        return id;
    }

    void update_sky() {
        auto payload = assets::EnvironmentTextureAsset{.encoded = {}, .sky = recipe};
        if (sky) {
            assets.replace(sky, std::move(payload));
        } else {
            sky = assets.create("Outdoor Sky", std::move(payload));
        }
    }

    void hour(float hours) {
        level.patch<scene::Environment>(level.active_environment, [&](auto& value) { value.sky_clock->hours = hours; });
    }
};

double mean_luminance(platform::LinearImage const& image, renderer::SurfaceIdImage const& ids, scene::EntityId id) {
    require(image.width == ids.width && image.height == ids.height, "Outdoor captures must share the same camera and pixel grid.");
    unsigned count = 0;
    double   sum = 0;
    for (unsigned y = 1; y + 1 < ids.height; ++y) {
        for (unsigned x = 1; x + 1 < ids.width; ++x) {
            std::size_t const index = static_cast<std::size_t>(y) * ids.width + x;
            // Exclude coverage edges where path camera jitter crosses the mask.
            if (ids.pixels[index] == id && ids.pixels[index - 1] == id && ids.pixels[index + 1] == id &&
                ids.pixels[index - ids.width] == id && ids.pixels[index + ids.width] == id) {
                auto const* pixel = image.pixels.data() + index * 4;
                require(std::isfinite(pixel[0]) && std::isfinite(pixel[1]) && std::isfinite(pixel[2]), "Outdoor radiance must be finite.");
                sum += .2126 * pixel[0] + .7152 * pixel[1] + .0722 * pixel[2];
                ++count;
            }
        }
    }
    require(count >= 8U, "The matched outdoor capture must include the selected receiver or sky.");
    return sum / count;
}

platform::LinearImage capture_outdoor(renderer::Renderer& renderer, scene::RenderWorldSnapshot const& world, bool path,
                                      std::filesystem::path const& filename = {}) {
    renderer::FrameOptions frame{.output = path ? renderer::Output::PathReference : renderer::Output::Lighting,
                                 .ambient_occlusion = false,
                                 .gpu_frustum_culling = false,
                                 .reference_samples = 12,
                                 .reference_bounces = 3,
                                 .reference_samples_per_frame = 12,
                                 .software_primary = path};
    auto const             start = Clock::now();
    static_cast<void>(renderer.set_world(world, path));
    auto const publish_ms = milliseconds(start);
    renderer.draw(world.camera, frame);
    EXPECT_EQ(renderer.frame_plan().executes(renderer::Stage::Sky), !path);
    EXPECT_EQ(renderer.timings().measured(renderer::Stage::Sky), renderer.timings().measured(renderer::Stage::Lighting));
    if (path) {
        require(renderer.frame_plan().primary.effective == renderer::FrameProvider::SoftwarePrimary && renderer.path_samples() == 12,
                "The matched Path Reference capture must accumulate software camera samples.");
    }
    if (!filename.empty()) {
        auto const image = renderer.capture_linear(frame.output);
        platform::write_png(filename, image.width, image.height, renderer.capture());
        std::cout << filename.filename().string() << " scene publication " << publish_ms << " ms, atmosphere "
                  << renderer.timings().stage(renderer::Stage::Atmosphere) << " ms, sky " << renderer.timings().stage(renderer::Stage::Sky)
                  << " ms, lighting " << renderer.timings().stage(renderer::Stage::Lighting) << " ms, path "
                  << renderer.timings().stage(renderer::Stage::Reference) << " ms\n";
        return image;
    }
    return renderer.capture_linear(frame.output);
}

double brightest_near_center(platform::LinearImage const& image) {
    double peak = 0;
    for (unsigned y = image.height / 2 - 2; y <= image.height / 2 + 2; ++y) {
        for (unsigned x = image.width / 2 - 2; x <= image.width / 2 + 2; ++x) {
            auto const* rgb = image.pixels.data() + (static_cast<std::size_t>(y) * image.width + x) * 4;
            peak = std::max(peak, .2126 * rgb[0] + .7152 * rgb[1] + .0722 * rgb[2]);
        }
    }
    return peak;
}

double center_luminance(platform::LinearImage const& image) {
    double sum = 0.0;
    for (unsigned y : {image.height / 2 - 1, image.height / 2}) {
        for (unsigned x : {image.width / 2 - 1, image.width / 2}) {
            auto const* rgb = image.pixels.data() + (static_cast<std::size_t>(y) * image.width + x) * 4U;
            sum += .2126 * rgb[0] + .7152 * rgb[1] + .0722 * rgb[2];
        }
    }
    return sum * .25;
}

void verify_clock_shadows(renderer::Renderer& renderer, OutdoorFixture& fixture, bool path) {
    std::array<double, 2> centers{};
    for (std::size_t sample = 0; sample < centers.size(); ++sample) {
        fixture.hour(sample == 0 ? 9.F : 15.F);
        auto world = scene::extract_render_world(fixture.level, fixture.assets);
        world.camera = {.position = {-3.5F, 10, 4}, .pitch = -.84F, .far_distance_m = 100, .vertical_fov_degrees = 40};
        static_cast<void>(capture_outdoor(renderer, world, false));
        auto const mask = renderer.capture_surface_ids();
        auto const shadowed = capture_outdoor(renderer, world, path);
        for (auto& light : world.lights) {
            light.properties.shadows = false;
        }
        auto const unshadowed = capture_outdoor(renderer, world, path);
        double     weight = 0, weighted_x = 0;
        for (std::size_t index = 0; index < mask.pixels.size(); ++index) {
            if (mask.pixels[index] == fixture.ground) {
                double const difference = unshadowed.pixels[index * 4U] - shadowed.pixels[index * 4U];
                if (difference > .05) {
                    weight += difference;
                    weighted_x += difference * static_cast<double>(index % mask.width);
                }
            }
        }
        require(weight > 1, "The clock sun must cast a measurable shadow on the ground.");
        centers[sample] = weighted_x / weight - mask.width * .5;
    }
    require(centers[0] < -4 && centers[1] > 4, "The morning and afternoon shadows must follow the celestial sun to opposite sides.");
}

void verify_night_background(renderer::Renderer& renderer, scene::RenderWorldSnapshot world, bool path,
                             std::filesystem::path const& evidence, std::string const& mode) {
    world.sections.clear();
    world.lights.clear();
    auto& sky = *world.environment.sky;
    auto& celestial = *world.environment.celestial;
    celestial.sun.direction = {0, -1, 0};
    celestial.sun_direct_illuminance = 0.F;
    sky.cloud_coverage = 0.F;
    sky.star_strength = 0.F;
    celestial.moon.direction = {0, .6F, .8F};
    celestial.moon_phase = 1.F;
    celestial.moon_direct_illuminance = .1F;
    world.camera.yaw = 0.F;
    world.camera.pitch = std::asin(.6F);
    world.camera.vertical_fov_degrees = 12.F;
    auto const full = capture_outdoor(renderer, world, path, evidence / (mode + "-full-moon.png"));
    // Keep the surroundings and source radiance per illuminated area fixed
    // so the test observes the terminator moving across the visible disc.
    celestial.moon_phase = .25F;
    celestial.moon_direct_illuminance = .025F;
    auto const crescent = capture_outdoor(renderer, world, path, evidence / (mode + "-crescent-moon.png"));
    require(center_luminance(full) > center_luminance(crescent) + .25,
            "The same centered moon must darken at the terminator when its illuminated fraction decreases.");

    celestial.moon_direct_illuminance = 0.F;
    world.camera.vertical_fov_degrees = 67.F;
    sky.star_strength = 1.F;
    auto const stars = capture_outdoor(renderer, world, path, evidence / (mode + "-stars.png"));
    sky.star_strength = 0.F;
    auto const bare = capture_outdoor(renderer, world, path);
    unsigned   brighter_pixels = 0U;
    for (std::size_t offset = 0; offset < stars.pixels.size(); offset += 4U) {
        brighter_pixels += stars.pixels[offset] - bare.pixels[offset] > 0.001F ? 1U : 0U;
    }
    require(brighter_pixels >= 8U && brighter_pixels < stars.width * stars.height / 10U,
            "Stars must add localized visible detail to the same night sky.");
}
} // namespace

TEST(RendererOutdoorSkyGpu, ClearSkyAgainstDoublePrecisionReference) {
    graphics::Device   device(test::validation());
    renderer::Renderer view(device, test::shader_assets());
    view.resize(64, 40);
    scene::RenderWorldSnapshot world;
    world.camera.vertical_fov_degrees = 15.F;
    world.environment.sky = assets::ProceduralSkyParameters{.width = 64, .height = 32};
    scene::update_sky_clock(world, {.hours = 10.F, .moon_lux = 0.F});
    auto& sky = *world.environment.sky;
    for (bool multiple : {false, true}) {
        sky.multiple_scattering = multiple;
        auto const expected = assets::bake_procedural_sky(sky, world.environment.celestial->sun);
        // Aim the central camera rays at exact reference texel centers.
        for (auto [x, y] : {std::pair{9U, 2U}, std::pair{32U, 9U}, std::pair{58U, 14U}}) {
            SCOPED_TRACE(::testing::Message() << "multiple=" << multiple << " x=" << x << " y=" << y);
            world.camera.pitch = (.5F - (y + .5F) / sky.height) * std::numbers::pi_v<float>;
            world.camera.yaw = (1.F - (x + .5F) / sky.width) * (2.F * std::numbers::pi_v<float>);
            auto const  actual = capture_outdoor(view, world, false);
            auto const* rgb = expected.pixels.data() + 4 * (y * sky.width + x);
            auto const  ref = .2126 * rgb[0] + .7152 * rgb[1] + .0722 * rgb[2];
            // The GPU uses 24 solar steps versus 48 here, FP16 tables and bilinear
            // angular interpolation. Allow 6% for these approximations while still
            // detecting a wrong sky direction or missing scattering contribution.
            EXPECT_NEAR(center_luminance(actual), ref, .06 * ref);
        }
    }
}

TEST(RendererOutdoorSkyGpu, LunarScatteringUsesSourceIlluminance) {
    graphics::Device   device(test::validation());
    renderer::Renderer view(device, test::shader_assets());
    view.resize(64, 40);
    scene::RenderWorldSnapshot world;
    world.camera.pitch = .35F; // Well clear of the lunar disc.
    world.camera.vertical_fov_degrees = 12.F;
    world.environment.sky = assets::ProceduralSkyParameters{.star_strength = 0.F};
    auto& sky = world.environment.celestial.emplace(scene::evaluate_sky_clock({.hours = 0.F, .sun_lux = 0.F}));
    sky.moon.direction = {0.F, .085F, std::sqrt(1.F - .085F * .085F)};
    sky.moon.illuminance = .1F;
    sky.moon_direct_illuminance = .05F;
    auto const faded = center_luminance(capture_outdoor(view, world, false));
    sky.moon_direct_illuminance = 0.F;
    auto const indirect = center_luminance(capture_outdoor(view, world, false));
    // Away from the disc, changing direct fade should leave the same FP16 texels.
    EXPECT_EQ(indirect, faded);
    sky.moon.illuminance = 0.F;
    EXPECT_GT(indirect, center_luminance(capture_outdoor(view, world, false)));
}

TEST(RendererOutdoorSkyGpu, PublicationCadenceAndCancellation) {
    OutdoorFixture     fixture;
    graphics::Device   device(test::validation());
    renderer::Renderer view(device, test::shader_assets());
    view.resize(128, 80);
    renderer::FrameOptions frame{.ambient_occlusion = false};
    auto                   world = scene::extract_render_world(fixture.level, fixture.assets);
    auto                   record = [&](bool cancel = false) {
        view.set_interactive_world(world, frame);
        view.prepare(world.camera, frame);
        static_cast<void>(device.begin());
        view.record(world.camera, frame);
        if (cancel)
            device.cancel_recording();
        else
            device.submit(true);
        return view.frame_plan().executes(renderer::Stage::Atmosphere);
    };
    EXPECT_TRUE(record(true));
    EXPECT_TRUE(record());
    EXPECT_FALSE(record());
    world.environment.sky->star_strength += .1F;
    EXPECT_FALSE(record());
    scene::update_sky_clock(world, {.playing = true});
    EXPECT_TRUE(record());
    EXPECT_EQ(view.sky_lighting_age(), 0U);
    for (unsigned i = 1; i <= 5; ++i) {
        scene::update_sky_clock(world, {.hours = 12.F + .01F * i, .playing = true});
        EXPECT_TRUE(record());
        EXPECT_EQ(view.sky_lighting_age(), i % 4);
    }
    view.draw(world.camera, frame);
    EXPECT_EQ(view.sky_lighting_age(), 0U);
    EXPECT_FALSE(record());
    // A small rewind and a forward tick with changed clock inputs must both
    // refresh the filtered strip. Unedited forward ticks still amortize it.
    auto tick = [&](scene::SkyClock clock, unsigned expected_age) {
        scene::update_sky_clock(world, clock);
        EXPECT_TRUE(record());
        EXPECT_EQ(view.sky_lighting_age(), expected_age);
    };
    tick({.hours = 12.049F, .playing = true}, 0);
    tick({.hours = 12.05F, .sun_lux = 0.F, .playing = true}, 0);
    tick({.hours = 12.06F, .sun_lux = 0.F, .playing = true}, 1);
    tick({.hours = 12.07F, .latitude_degrees = 20.F, .sun_lux = 0.F, .playing = true}, 0);
    tick({.hours = 23.99F, .playing = true}, 0);
    tick({.date = 20260321U, .hours = .01F, .playing = true}, 1);
    world.environment.sky->ozone_density = .2F;
    EXPECT_TRUE(record());
    EXPECT_EQ(view.sky_lighting_age(), 0U);
}

TEST(RendererOutdoorSkyGpu, MatchedRasterAndSoftwarePath) {
    test::TestDirectory evidence;
    OutdoorFixture      fixture;
    graphics::Device    device(test::validation());
    renderer::Renderer  renderer(device, test::shader_assets());
    renderer.resize(192, 120);
    for (bool path : {false, true}) {
        std::string const          mode = path ? "path" : "raster";
        renderer::SurfaceIdImage   mask;
        scene::RenderWorldSnapshot night;
        std::array<double, 4>      sky{}, reference{};
        std::array                 hours{6.F, 12.F, 18.F, 0.F};
        std::array                 names{"dawn", "noon", "dusk", "midnight"};
        for (std::size_t index = 0; index < hours.size(); ++index) {
            fixture.hour(hours[index]);
            auto const start = Clock::now();
            auto const world = scene::extract_render_world(fixture.level, fixture.assets);
            std::cout << mode << ' ' << names[index] << " environment evaluation " << milliseconds(start) << " ms\n";
            require(world.environment.celestial && world.environment.celestial->clock.hours == hours[index],
                    "Each captured clock state must be the one evaluated for both environment and lights.");
            if (mask.pixels.empty()) {
                static_cast<void>(capture_outdoor(renderer, world, false));
                mask = renderer.capture_surface_ids();
            }
            auto const image = capture_outdoor(renderer, world, path, evidence.path() / (mode + '-' + names[index] + ".png"));
            sky[index] = mean_luminance(image, mask, 0);
            reference[index] = mean_luminance(image, mask, fixture.near_object);
            if (hours[index] == 0.F) {
                night = world;
            }
        }
        std::cout << mode << " sky dawn/noon/dusk/midnight " << sky[0] << '/' << sky[1] << '/' << sky[2] << '/' << sky[3] << ", receiver "
                  << reference[0] << '/' << reference[1] << '/' << reference[2] << '/' << reference[3] << '\n';
        require(sky[1] > sky[3] * 2.0 && reference[1] > reference[3] * 2.0,
                "The same receiver and visible sky must be brighter at noon than midnight in each render mode.");

        fixture.hour(12);
        auto const clear = scene::extract_render_world(fixture.level, fixture.assets);
        auto const clear_image = capture_outdoor(renderer, clear, path);
        ASSERT_TRUE(clear.environment.sky);
        ASSERT_FALSE(clear.environment.encoded);
        ASSERT_TRUE(clear.environment.celestial);
        ASSERT_EQ(std::ranges::count(clear.lights, scene::CelestialBody::Sun, &scene::EvaluatedLight::celestial), 1);

        // At zero sky strength the direct contribution should be identical to one
        // independent light per visible body with no atmosphere in the scene.
        auto direct = clear;
        direct.environment.strength = 0;
        auto lamps = direct;
        lamps.environment = {};
        lamps.environment.strength = 0;
        for (std::size_t i = 0; i < lamps.lights.size(); ++i) {
            lamps.lights[i].celestial = scene::CelestialBody::None;
            lamps.lights[i].entity = static_cast<scene::EntityId>(1000 + i);
        }
        auto const direct_image = capture_outdoor(renderer, direct, path);
        auto const lamps_image = capture_outdoor(renderer, lamps, path);
        auto const direct_luminance = mean_luminance(direct_image, mask, fixture.near_object);
        EXPECT_GT(direct_luminance, 0.0);
        // Allow .002 linear luminance for FP16 rounding and camera sampling on
        // the receiver. An extra or missing direct sun would exceed this by far.
        EXPECT_NEAR(direct_luminance, mean_luminance(lamps_image, mask, fixture.near_object), .002);

        // A second authored directional adds energy to receivers but must leave
        // the atmosphere and the camera background unchanged.
        auto combined = clear;
        combined.lights.push_back(lamps.lights.front());
        auto const combined_image = capture_outdoor(renderer, combined, path);
        EXPECT_GT(mean_luminance(combined_image, mask, fixture.near_object), mean_luminance(clear_image, mask, fixture.near_object));
        // Allow .002 for subpixel variation near the jittered sky mask boundary,
        // well below the background shift if the lamp also drove the atmosphere.
        EXPECT_NEAR(mean_luminance(combined_image, mask, 0), mean_luminance(clear_image, mask, 0), .002);
        auto indirect = clear;
        indirect.lights.clear();
        auto const indirect_image = capture_outdoor(renderer, indirect, path);
        EXPECT_GT(mean_luminance(indirect_image, mask, fixture.near_object), 0.0);
        require(mean_luminance(indirect_image, mask, fixture.near_object) < mean_luminance(clear_image, mask, fixture.near_object),
                "The noon receiver must measurably depend on the directional lights in addition to the environment.");

        auto disc = clear;
        disc.environment.sky->cloud_coverage = 0.F;
        auto const direction = clear.environment.celestial->sun.direction;
        disc.camera.yaw = std::atan2(direction[0], direction[2]);
        disc.camera.pitch = std::asin(direction[1]);
        disc.camera.vertical_fov_degrees = 38;
        auto const sun = capture_outdoor(renderer, disc, path, evidence.path() / (mode + "-sun.png"));
        // Retain procedural scattering while suppressing just the camera disc.
        disc.environment.celestial->sun_direct_illuminance = 0.F;
        require(brightest_near_center(sun) > brightest_near_center(capture_outdoor(renderer, disc, path)) + .05,
                "The camera-only solar disc must be centered at the evaluated sun direction in each render mode.");
        verify_night_background(renderer, std::move(night), path, evidence.path(), mode);

        for (float coverage : {0.F, 1.F}) {
            fixture.recipe.cloud_coverage = coverage;
            fixture.update_sky();
            auto const cloud_world = scene::extract_render_world(fixture.level, fixture.assets);
            auto const cloud_image =
                capture_outdoor(renderer, cloud_world, path, evidence.path() / (mode + (coverage == 0 ? "-clear.png" : "-overcast.png")));
            require(cloud_world.environment.celestial == clear.environment.celestial &&
                        std::abs(mean_luminance(cloud_image, mask, 0) - mean_luminance(clear_image, mask, 0)) > .005,
                    "Cloud coverage must change the visible sky while leaving the celestial light state intact.");
        }
        fixture.recipe.cloud_coverage = .52F;
        fixture.update_sky();

        fixture.level.patch<scene::Environment>(fixture.level.active_environment, [&](auto& environment) {
            environment.aerial_strength = 4.F;
            environment.fog_density_per_m = .028F;
            environment.fog_height_falloff_m = 2.F;
            environment.fog_range_m = 380.F;
        });
        auto const mist = scene::extract_render_world(fixture.level, fixture.assets);
        auto const mist_image = capture_outdoor(renderer, mist, path, evidence.path() / (mode + "-noon-fog.png"));
        auto const shift = [&](scene::EntityId receiver) {
            auto const bare = mean_luminance(clear_image, mask, receiver);
            return std::abs(mean_luminance(mist_image, mask, receiver) - bare) / std::max(bare, 1e-6);
        };
        std::cout << mode << " near/far atmosphere relative variation " << shift(fixture.near_object) << '/' << shift(fixture.far_object)
                  << '\n';
        auto const near_shift = shift(fixture.near_object);
        auto const far_shift = shift(fixture.far_object);
        require(near_shift < .04 && far_shift > .04 && far_shift > 3.0 * near_shift,
                "Aerial perspective and low fog should affect the distant ridge more than the nearby receiver.");
        fixture.level.patch<scene::Environment>(fixture.level.active_environment, [&](auto& value) {
            value.aerial_strength = 0;
            value.fog_density_per_m = 0;
        });
        verify_clock_shadows(renderer, fixture, path);
    }
    auto const path = evidence.path() / L"Outdoor.tproject";
    auto       catalog = fixture.assets;
    auto       startup = catalog.create("Outdoor Sky", assets::SceneAsset{fixture.level}, L"Scenes");
    scene::create_native_project(path, "Outdoor Sky", catalog, startup);
    auto const reopened = scene::open_scene(path);
    auto const before = scene::extract_render_world(fixture.level, fixture.assets);
    auto const after = scene::extract_render_world(reopened.document, reopened.assets);
    require(before.environment == after.environment && !after.environment.encoded,
            "The matched Level and its Sky recipe must reproduce the same environment after reopen.");
    device.wait_idle();
}
