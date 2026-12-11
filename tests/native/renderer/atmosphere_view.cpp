#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace {
using namespace tajs;

// Numerical midpoint integration of the density, independent of the closed
// form in the production shader. Include a segment crossing the fog base.
double reference_column(double origin, double direction, double distance, double scale) {
    constexpr unsigned samples = 4096;
    double const       step = distance / samples;
    double             sum = 0;
    for (unsigned index = 0; index < samples; ++index) {
        double const height = origin + direction * step * (index + 0.5);
        sum += std::exp(-std::max(0.0, height) / scale);
    }
    return sum * step;
}

constexpr std::array<double, 3> color{0.8, 0.6, 0.4};
constexpr std::array            ground{0.14, 0.13, 0.12};
constexpr std::array            zenith{0.23, 0.28, 0.36};

void check_segment(renderer::Renderer& view, double distance, float camera_height, bool path) {
    auto world = test::world();
    world.camera.position = {0, camera_height, 0};
    world.camera.pitch = -0.025F;
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = world.camera.orthographic_height_m = 0.02F;
    world.camera.near_distance_m = 0.0F;
    world.camera.far_distance_m = 2500.0F;
    auto& atmosphere = world.environment.atmosphere;
    atmosphere = {.aerial_strength = 8.0F,
                  .rayleigh_density = 1.0F,
                  .mie_density = 2.0F,
                  .observer_altitude_m = 2.0F,
                  .fog_density_per_m = .012F,
                  .fog_base_height_m = 0.0F,
                  .fog_height_falloff_m = 10.0F,
                  .fog_range_m = 400.0F};
    auto object = test::section(1);
    object.material.unlit = true;
    object.material.base_color = {static_cast<float>(color[0]), static_cast<float>(color[1]), static_cast<float>(color[2])};
    double const vertical = std::sin(world.camera.pitch);
    double const horizontal = std::cos(world.camera.pitch);
    test::set_translation(object, {0, camera_height + static_cast<float>(distance * vertical),
                                   static_cast<float>(distance * horizontal) - object.mesh->min.z});
    world.sections.push_back(std::move(object));

    static_cast<void>(test::publish(view, world, path));
    renderer::FrameOptions frame{.output = path ? renderer::Output::PathReference : renderer::Output::Lighting};
    frame.reference_samples = 1;
    frame.reference_bounces = 1;
    view.draw(world.camera, frame);
    auto const image = view.capture_linear(frame.output);
    auto const pixel = (image.width * (image.height / 2) + image.width / 2) * 4;

    double const altitude = camera_height + atmosphere.observer_altitude_m;
    double const air = atmosphere.rayleigh_density * reference_column(altitude, vertical, distance, 8000.0);
    double const aerosol = atmosphere.mie_density * reference_column(altitude, vertical, distance, 1200.0);
    double const fog = atmosphere.fog_density_per_m *
                       reference_column(camera_height, vertical, std::min(distance, static_cast<double>(atmosphere.fog_range_m)), 10.0);
    // Compare against the procedural recipe's sea-level RGB Rayleigh and
    // neutral Mie extinction (per meter) with an independent column integral.
    constexpr std::array rayleigh{5.802e-6, 13.558e-6, 33.1e-6};
    constexpr double     mie_extinction = 4.44e-6;
    // The airlight lookup lifts downward rays to a Y component of 0.01 before
    // normalization so they sample the horizon sky instead of the ground.
    double const sky_mix = 0.5 + 0.005 / std::hypot(horizontal, 0.01);
    for (unsigned channel = 0; channel < 3; ++channel) {
        double const aerial = atmosphere.aerial_strength * (rayleigh[channel] * air + mie_extinction * aerosol);
        double const total = aerial + fog;
        double const source = (aerial * std::lerp(ground[channel], zenith[channel], sky_mix) + fog * zenith[channel]) / total;
        double const expected = color[channel] * std::exp(-total) - source * std::expm1(-total);
        EXPECT_NEAR(image.pixels[pixel + channel], expected, 0.001)
            << "channel " << channel << ", camera height " << camera_height << ", distance " << distance << ", path " << path;
    }
}

void check_fog_background(renderer::Renderer& view, bool path) {
    auto world = test::world();
    world.camera.position = {0, -1, 0};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = world.camera.orthographic_height_m = 0.02F;
    world.environment.atmosphere.fog_density_per_m = .5F;
    world.environment.atmosphere.fog_range_m = 2.0F;
    static_cast<void>(test::publish(view, world, path));
    renderer::FrameOptions frame{.output = path ? renderer::Output::PathReference : renderer::Output::Lighting};
    frame.reference_samples = 1;
    frame.reference_bounces = 1;
    view.draw(world.camera, frame);
    auto const   image = view.capture_linear(frame.output);
    auto const   pixel = (image.width * (image.height / 2) + image.width / 2) * 4;
    double const transmission = std::exp(-1.0);
    for (unsigned channel = 0; channel < 3; ++channel) {
        auto const horizon = 0.5 * (ground[channel] + zenith[channel]);
        EXPECT_NEAR(image.pixels[pixel + channel], std::lerp(zenith[channel], horizon, transmission), 0.001)
            << "Built-in background with fog, channel " << channel << ", path " << path;
    }
}
} // namespace

TEST(RendererAtmosphereViewGpu, MetricOpticalDepth) {
    graphics::Device   device(test::use_warp(), test::validation());
    renderer::Renderer view(device, test::shader_assets());
    view.resize(21, 21);
    for (bool const path : {false, true}) {
        check_segment(view, 1, 5, path);
        check_segment(view, 2000, 5, path);
        check_segment(view, 2000, 150, path);
        check_fog_background(view, path);
    }
}
