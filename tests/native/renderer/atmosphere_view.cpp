#include "tests/support/primary_cases.h"
#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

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

// For the built-in gradient L(u) = (ground + zenith + u*(zenith-ground))/2,
// u is the cosine from up. The normalized diffuse sky integral is
// integral[0,1] 2*u*L(u) du. A single zenith sample overestimates it.
constexpr double diffuse_sky(unsigned channel) { return (ground[channel] + 5 * zenith[channel]) / 6; }

std::array<float, 3> fogged_target(renderer::Renderer& view, bool path, float distance, float value) {
    auto world = test::world();
    world.camera.position = {0, -1, 0};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = world.camera.orthographic_height_m = .02F;
    world.camera.near_distance_m = 0.F;
    world.environment.atmosphere = {.fog_density_per_m = .5F, .fog_base_height_m = 0.F, .fog_range_m = 2.F};
    auto target = test::section(1);
    target.material.unlit = true;
    target.material.base_color = {value, value, value};
    test::set_translation(target, {0, -1, distance - target.mesh->min.z});
    world.sections.push_back(std::move(target));
    static_cast<void>(test::publish(view, world, path));
    renderer::FrameOptions frame{.output = path ? renderer::Output::PathReference : renderer::Output::Lighting};
    frame.reference_samples = 1;
    frame.reference_bounces = 1;
    view.draw(world.camera, frame);
    test::require(view.frame_plan().available() && view.frame_plan().integrates_paths() == path, "Requested fog path unavailable");
    auto const image = view.capture_linear(frame.output);
    auto const pixel = (image.width * (image.height / 2) + image.width / 2) * 4;
    return {image.pixels.at(pixel), image.pixels.at(pixel + 1), image.pixels.at(pixel + 2)};
}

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
        double const source = (aerial * std::lerp(ground[channel], zenith[channel], sky_mix) + fog * diffuse_sky(channel)) / total;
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
        EXPECT_NEAR(image.pixels[pixel + channel], std::lerp(diffuse_sky(channel), horizon, transmission), 0.001)
            << "Built-in background with fog, channel " << channel << ", path " << path;
    }
    frame.output = renderer::Output::Lighting;
    frame.path_transport = path;
    frame.visible_background = false;
    view.draw(world.camera, frame);
    auto const hidden = view.capture_linear();
    for (unsigned channel = 0; channel < 3; ++channel)
        EXPECT_EQ(hidden.pixels[pixel + channel], 0.F) << "Hidden camera miss with height fog, path " << path;
}

void check_primary_provider_parity(renderer::Renderer& view, bool has_silhouette, bool authored_sky) {
    using namespace renderer;
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = world.camera.orthographic_height_m = 8.0F;
    world.lights.clear();
    if (authored_sky) {
        world.camera.pitch = .17F;
        world.environment.sky = assets::ProceduralSkyParameters{.cloud_coverage = .35F};
        world.environment.celestial = scene::evaluate_sky_clock({});
    }
    if (has_silhouette) {
        auto& object = world.sections.emplace_back(test::section(1));
        object.material.unlit = true;
        object.material.base_color = {0.72F, .08F, .03F};
        test::set_scale(object, {3.0F, 3.0F, .25F});
    }
    FrameOptions frame{.ambient_occlusion = false, .reference_samples = 1U, .reference_bounces = 1U};
    float        builtin_red = 0.F;
    if (authored_sky) {
        auto control = world;
        control.environment = {};
        static_cast<void>(test::publish(view, control, true));
        view.draw(control.camera, frame);
        builtin_red = view.capture_linear().pixels[0];
    }
    static_cast<void>(test::publish(view, world, true));
    view.draw(world.camera, frame);
    auto const raster_baseline = view.capture_linear();
    auto const center = 4U * ((raster_baseline.height / 2U) * raster_baseline.width + raster_baseline.width / 2U);
    if (authored_sky) {
        // The corner misses the silhouette. Require a visible difference well above FP16 rounding
        // so agreement between providers cannot hide a shared fallback to the built-in gradient.
        EXPECT_GT(std::abs(raster_baseline.pixels[0] - builtin_red), .01F);
    } else {
        EXPECT_NEAR(raster_baseline.pixels[0], static_cast<float>((ground[0] + zenith[0]) * .5), 1e-5F);
    }
    EXPECT_NEAR(raster_baseline.pixels[center], has_silhouette ? .72F : raster_baseline.pixels[0], 1e-5F);
    for (bool const path : {false, true}) {
        frame.path_transport = path;
        for (auto const& provider : tajs::test::primary_cases) {
            provider.apply(frame);
            for (float const batch : {0.F, 1.F, 4.F, 8.F}) {
                if (batch > 0.F && (!path || !authored_sky)) {
                    continue;
                }
                SCOPED_TRACE(::testing::Message() << "path " << path << ", provider " << provider.label << ", batch " << batch);
                frame.reference_samples = batch > 0.F ? 8U : 1U;
                frame.reference_samples_per_frame = std::max(batch, 1.F);
                view.reset_surface_history();
                for (unsigned iteration = 0; iteration < 8; ++iteration) {
                    view.draw(world.camera, frame);
                    if (!path || view.path_samples() == frame.reference_samples) {
                        break;
                    }
                }
                auto const& plan = view.frame_plan();
                EXPECT_TRUE(provider.matches(plan));
                EXPECT_EQ(plan.path_uses_surface(), path && !frame.software_primary());
                if (path) {
                    EXPECT_EQ(view.path_samples(), frame.reference_samples);
                }
                auto const image = view.capture_linear();
                // Orthographic sky rays are parallel. An independent camera ray
                // and a jittered raster frame can sample different edges. Check
                // both stable regions at the matched total, including when a
                // raster batch shares one edge sample across several paths.
                if (!has_silhouette) {
                    test::require_close_images(
                        image, raster_baseline, 3, [](float, float) { return 1e-5F; }, "Sky-only primary provider parity");
                } else {
                    for (unsigned channel = 0; channel < 3; ++channel) {
                        EXPECT_NEAR(image.pixels[channel], raster_baseline.pixels[channel], 1e-5F);
                        // The raster guides store vertex modulation in FP16.
                        // Allow the adjacent value below unity and FP32 accumulation error.
                        auto const expected = raster_baseline.pixels[center + channel];
                        EXPECT_NEAR(image.pixels[center + channel], expected, expected / 2048.0F + 1e-6F);
                    }
                }
            }
        }
    }
}
} // namespace

TEST(RendererAtmosphereViewGpu, HomogeneousFogAttenuatesOnlyUpToItsRange) {
    graphics::Device   device(test::validation());
    renderer::Renderer view(device, test::shader_assets());
    view.resize(21, 21);
    // Both horizontal rays stay below the base. Subtract the same in-scattering
    // from black and white unlit targets to isolate T, independent of sky color.
    // At 0.5/m the optical depth is 0.5 at one metre and capped at 1 beyond two.
    for (bool path : {false, true}) {
        for (auto [distance, depth] : {std::pair{1.F, .5}, {4.F, 1.}}) {
            SCOPED_TRACE(::testing::Message() << "path " << path << ", metres " << distance);
            auto const black = fogged_target(view, path, distance, 0);
            auto const white = fogged_target(view, path, distance, 1);
            // Allow one FP16 step at unit intensity for the readback difference.
            for (unsigned c = 0; c < 3; ++c)
                EXPECT_NEAR(white[c] - black[c], std::exp(-depth), .001) << "channel " << c;
        }
    }
}

TEST(RendererAtmosphereViewGpu, MetricOpticalDepth) {
    graphics::Device   device(test::validation());
    renderer::Renderer view(device, test::shader_assets());
    view.resize(21, 21);
    for (bool const path : {false, true}) {
        check_segment(view, 1, 5, path);
        check_segment(view, 2000, 5, path);
        check_segment(view, 2000, 150, path);
        check_fog_background(view, path);
    }
}

TEST(RendererAtmosphereViewHardware, PrimaryProviderParity) {
    graphics::Device   device(test::validation());
    renderer::Renderer view(device, test::shader_assets());
    view.resize(21U, 21U);
    check_primary_provider_parity(view, false, false);
    check_primary_provider_parity(view, false, true);
    check_primary_provider_parity(view, true, true);
}
