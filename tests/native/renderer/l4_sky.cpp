#include "tests/support/graphics.h"
#include "tests/support/primary_cases.h"
#include "tests/support/render_fixture.h"

#include <array>
#include <cmath>
#include <iostream>

namespace {
using namespace tajs;
using namespace tajs::renderer;
constexpr unsigned   side = 17;
constexpr unsigned   center = 4 * (side * side / 2);
constexpr std::array horizon{.60, .56, .57}, zenith{.28, .40, .66};

// Remove all solar, lunar, cloud and star radiance. The remaining upper
// hemisphere at strength 1000 is an affine function of elevation sine.
scene::RenderWorldSnapshot night() {
    scene::RenderWorldSnapshot world;
    world.camera.position = {0, 6, 0};
    world.camera.pitch = -1.55F;
    world.environment.strength = 1000;
    world.environment.sky = assets::ProceduralSkyParameters{.star_strength = 0};
    auto& sky = world.environment.celestial.emplace(scene::evaluate_sky_clock({.hours = 0, .sun_lux = 0, .moon_lux = 0, .playing = true}));
    sky.sun_altitude_sine = -.4F;
    auto& box = world.sections.emplace_back(test::section(1));
    box.material.base_color = {1, 1, 1};
    box.material.metallic = 0;
    box.material.specular_factor = 0;
    box.bounds = world.bounds = test::bounds(box);
    return world;
}

FrameOptions isolated() {
    FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false};
    frame.direct_diffuse = frame.direct_specular = frame.surface_emission = false;
    frame.transmission = frame.participating_media = false;
    return frame;
}

// The filtered strip stores normalized incident radiance, weighted by
// Smith G1 times the GGX distribution. Integrate in outgoing cosine instead
// of reproducing the shader's 48 half-vector directions.
double filtered_mean(double r) {
    double sum = 0, moment = 0;
    for (unsigned i = 0; i < 32768; ++i) {
        double mu = (i + .5) / 32768;
        double a2 = std::pow(r, 4);
        double g = 2 * mu / (mu + std::sqrt(mu * mu + a2 * (1 - mu * mu)));
        double w = g / std::pow(1 + (a2 - 1) * (1 + mu) * .5, 2);
        sum += w;
        moment += w * mu;
    }
    return moment / sum;
}

TEST(RendererL4SkyGpu, NightHemisphere) {
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(side, side);
    for (auto primary : test::primary_cases) {
        SCOPED_TRACE(primary.label);
        auto world = night();
        auto frame = isolated();
        primary.apply(frame);
        auto& m = world.sections.front().material;
        for (unsigned tile = 0; tile < 4; ++tile) {
            SCOPED_TRACE(tile);
            bool diffuse = tile == 0;
            m.metallic = diffuse ? 0.F : 1.F;
            m.specular_factor = m.metallic;
            m.roughness = diffuse ? .5F : float(tile) / 3;
            select_frame_output(frame, diffuse ? Output::EnvironmentDiffuse : Output::EnvironmentSpecular);
            test::publish(viewer, world, frame.software_primary());
            viewer.draw(world.camera, frame);
            ASSERT_TRUE(primary.matches(viewer.frame_plan()));
            auto image = viewer.capture_linear(frame.output);
            // Normalize glossy channels by RGB sum to isolate the filter
            // from the scalar white-metal BRDF response tested elsewhere.
            double mu = diffuse ? 2. / 3 : filtered_mean(m.roughness);
            double actual_sum = 0, expected_sum = 0;
            for (unsigned k = 0; k < 3; ++k) {
                actual_sum += image.pixels.at(center + k);
                expected_sum += std::lerp(horizon[k], zenith[k], mu);
            }
            ASSERT_GT(actual_sum, .1);
            for (unsigned k = 0; k < 3; ++k) {
                double actual = image.pixels.at(center + k) * (diffuse ? 1. : expected_sum / actual_sum);
                double expected = std::lerp(horizon[k], zenith[k], mu);
                // FP16 atlas and finite angular sampling, including the
                // small tilt of the mirror ray away from the pole.
                EXPECT_NEAR(actual, expected, .003) << k;
            }
        }
    }
}

TEST(RendererL4SkyGpu, FilteredRadianceAge) {
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(side, side);
    auto world = night();
    auto frame = isolated();
    select_frame_output(frame, Output::EnvironmentDiffuse);
    auto&        sky = *world.environment.celestial;
    double const diffuse = (horizon[0] + 2 * zenith[0]) / 3;
    // Controlled twilight ramp. Keep the recipe and playback inputs
    // constant and vary only the evaluated altitude and time.
    for (unsigned tick = 0; tick <= 5; ++tick) {
        sky.elapsed_hours += .01;
        sky.clock.hours += .01F;
        sky.sun_altitude_sine = -.17F - .003F * tick;
        viewer.set_interactive_world(world, frame);
        viewer.prepare(world.camera, frame);
        static_cast<void>(device.begin());
        viewer.record(world.camera, frame);
        device.submit(true);
        unsigned age = tick % 4;
        ASSERT_EQ(viewer.sky_lighting_age(), age);
        auto expected = [&](unsigned t) {
            double x = .5 + t / 60.;
            return diffuse * x * x * (3 - 2 * x);
        };
        auto actual = viewer.capture_linear(frame.output).pixels.at(center);
        std::cout << "Sky tick=" << tick << " age=" << age << " diffuse=" << actual << " current=" << expected(tick) << '\n';
        EXPECT_NEAR(actual, expected(tick - age), .002);
        if (tick == 5) {
            viewer.draw(world.camera, frame);
            EXPECT_EQ(viewer.sky_lighting_age(), 0U);
            EXPECT_NEAR(viewer.capture_linear(frame.output).pixels.at(center), expected(tick), .002);
        }
    }
}
} // namespace
