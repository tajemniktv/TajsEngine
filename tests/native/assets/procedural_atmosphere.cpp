#include "tests/support/environment.h"
#include "engine/assets/procedural_sky.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
#include <numbers>
#include <stdexcept>

namespace {
using namespace tajs;

using tajs::test::require;

void finite_image(core::LinearImage const& image) {
    for (std::size_t index = 0U; index < image.pixels.size(); ++index) {
        require(std::isfinite(image.pixels[index]) && image.pixels[index] >= 0.F, "Atmospheric radiance must be finite and nonnegative.");
        if (index % 4U == 3U) {
            require(image.pixels[index] == 1.F, "Sky pixels must have opaque alpha.");
        }
    }
}

void absorption_reference() {
    assets::ProceduralSkyParameters parameters{.rayleigh_density = 0.F,
                                               .mie_density = 0.F,
                                               .observer_altitude_m = .01F,
                                               .ground_albedo = {1.F, 1.F, 1.F},
                                               .width = 32U,
                                               .height = 16U,
                                               .ozone_density = 0.F,
                                               .multiple_scattering = false};
    assets::ProceduralSkySun const  sun{.direction = {0.F, 1.F, 0.F}, .illuminance = std::numbers::pi_v<float>};
    constexpr std::array            coefficients{0.650e-6, 1.881e-6, 0.085e-6};
    for (float const density : {0.F, 1.F, 2.F, 20.F}) {
        parameters.ozone_density = density;
        auto const image = assets::bake_procedural_sky(parameters, sun);
        finite_image(image);
        auto const ground_pixel = (static_cast<std::size_t>(parameters.height - 1U) * parameters.width) * 4U;
        for (unsigned channel = 0U; channel < 3U; ++channel) {
            // With no scattering, white ground at normal solar incidence has
            // L = E/pi * exp(-sigma * integrated_density). The independent
            // analytic integral of the ozone tent is exactly 15,000 metres.
            double const reference = std::exp(-coefficients[channel] * 15'000.0 * density);
            require(std::abs(image.pixels[ground_pixel + channel] - reference) <= reference * .003 + 1e-6,
                    "Ozone-only transport must match the analytic Beer-Lambert / Lambertian reference.");
            require(image.pixels[channel] == 0.F, "An absorbing atmosphere must not create scattering or a second solar disc.");
        }
    }
}

void higher_orders() {
    assets::ProceduralSkyParameters parameters{.ground_albedo = {0.F, 0.F, 0.F}, .width = 32U, .height = 16U, .multiple_scattering = false};
    assets::ProceduralSkySun        sun{.direction = {1.F, .15F, 0.F}, .illuminance = 3.F};
    auto const                      single = assets::bake_procedural_sky(parameters, sun);
    parameters.multiple_scattering = true;
    auto const multiple = assets::bake_procedural_sky(parameters, sun);
    finite_image(multiple);
    double gain = 0.0;
    for (std::size_t index = 0U; index < single.pixels.size(); ++index) {
        if (index % 4U != 3U) {
            require(multiple.pixels[index] + 1e-7F >= single.pixels[index],
                    "Higher scattering orders must add a nonnegative contribution to the same first-order solution.");
            gain += multiple.pixels[index] - single.pixels[index];
        }
    }
    require(gain > .01, "Multiple scattering must actually contribute to a lit atmosphere.");
    sun.illuminance *= 2.F;
    auto const brighter = assets::bake_procedural_sky(parameters, sun);
    for (std::size_t index = 0U; index < multiple.pixels.size(); ++index) {
        if (index % 4U != 3U) {
            require(std::abs(brighter.pixels[index] - 2.F * multiple.pixels[index]) < 1e-6F,
                    "All scattering orders must remain linear in solar illuminance.");
        }
    }
    sun.illuminance = 3.F;
    parameters.ground_albedo = {1.F, 1.F, 1.F};
    auto const reflective_ground = assets::bake_procedural_sky(parameters, sun);
    double     sky_gain = 0.0;
    for (std::size_t index = 0U; index < multiple.pixels.size() / 2U; ++index) {
        if (index % 4U != 3U) {
            sky_gain += reflective_ground.pixels[index] - multiple.pixels[index];
        }
    }
    require(sky_gain > .001, "Sunlight reflected by ground must reach the upper sky through higher-order atmospheric scattering.");
    sun.illuminance = 0.F;
    auto const dark = assets::bake_procedural_sky(parameters, sun);
    for (std::size_t index = 0U; index < dark.pixels.size(); ++index) {
        require(dark.pixels[index] == (index % 4U == 3U ? 1.F : 0.F), "The approximation must not create light without an active source.");
    }
}

void absorption_monotonicity_and_bounds() {
    assets::ProceduralSkyParameters parameters{
        .ground_albedo = {0.F, 0.F, 0.F}, .width = 32U, .height = 16U, .ozone_density = 0.F, .multiple_scattering = false};
    assets::ProceduralSkySun const sun{.direction = {1.F, .05F, 0.F}, .illuminance = 3.F};
    auto const                     clear = assets::bake_procedural_sky(parameters, sun);
    parameters.ozone_density = 2.F;
    auto const absorbing = assets::bake_procedural_sky(parameters, sun);
    double     reduction = 0.0;
    for (std::size_t index = 0U; index < clear.pixels.size(); ++index) {
        if (index % 4U != 3U) {
            require(absorbing.pixels[index] <= clear.pixels[index] + 1e-7F,
                    "Adding absorption must never increase a fixed single-scattering path contribution.");
            reduction += clear.pixels[index] - absorbing.pixels[index];
        }
    }
    require(reduction > .001, "The ozone parameter must affect atmospheric extinction.");
    parameters.rayleigh_density = parameters.mie_density = parameters.ozone_density = 20.F;
    parameters.mie_anisotropy = .95F;
    parameters.observer_altitude_m = 70'000.F;
    parameters.ground_albedo = {1.F, 1.F, 1.F};
    parameters.multiple_scattering = true;
    parameters.width = 16U;
    parameters.height = 8U;
    finite_image(assets::bake_procedural_sky(parameters, sun));
    for (float const invalid : {-1.F, 20.01F, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()}) {
        parameters.ozone_density = invalid;
        bool rejected = false;
        try {
            assets::validate_procedural_sky(parameters);
        } catch (std::invalid_argument const&) {
            rejected = true;
        }
        require(rejected, "Invalid ozone density must be rejected before table generation.");
    }
}

void clouds_and_night() {
    assets::ProceduralSkyParameters sky{.rayleigh_density = 0.F,
                                        .mie_density = 0.F,
                                        .ground_albedo = {},
                                        .width = 64U,
                                        .height = 32U,
                                        .ozone_density = 0.F,
                                        .multiple_scattering = false};
    assets::ProceduralSkySun        sun{.direction = {0.F, 1.F, 0.F}};
    assets::ProceduralSkyState      state;
    auto const                      clear = assets::bake_procedural_sky(sky, sun, state);
    auto const                      coverage = [](core::LinearImage const& image) {
        unsigned   count = 0U;
        auto const half_pixels = static_cast<std::size_t>(image.width) * image.height / 2U;
        for (std::size_t index = 0; index < half_pixels; ++index) {
            count += image.pixels[4U * index] > 0.01F ? 1U : 0U;
        }
        return count;
    };
    sky.cloud_coverage = 0.46F;
    auto const broken = assets::bake_procedural_sky(sky, sun, state);
    finite_image(broken);
    require(coverage(clear) == 0U && coverage(broken) > 102U && coverage(broken) < 922U,
            "Broken clouds must cover only some of the otherwise clear upper hemisphere.");
    require(assets::bake_procedural_sky(sky, sun, state).pixels == broken.pixels,
            "A sky recipe and evaluated time must reproduce the same cloudy environment.");
    state.elapsed_hours += 1.0;
    require(assets::bake_procedural_sky(sky, sun, state).pixels != broken.pixels,
            "Advancing the clock must drift clouds even with a fixed sun.");
    sky.cloud_drift_mps = 0.F;
    auto const stationary = assets::bake_procedural_sky(sky, sun, state);
    state.elapsed_hours += 1.0;
    require(assets::bake_procedural_sky(sky, sun, state).pixels == stationary.pixels,
            "Zero drift must keep the same cloud pattern as time advances.");
    sky.cloud_height_m *= 2.F;
    require(assets::bake_procedural_sky(sky, sun, state).pixels != stationary.pixels,
            "Cloud altitude must change the apparent shape of a fixed cloud field.");
    sky.cloud_coverage = 1.F;
    auto const overcast = assets::bake_procedural_sky(sky, sun, state);
    require(coverage(overcast) == 1024U, "Overcast must cover the whole upper hemisphere.");
    sky.night_exposure_ev = 2.F;
    require(assets::bake_procedural_sky(sky, sun, state).pixels == overcast.pixels, "Night exposure must preserve the daytime sky.");

    sky.cloud_coverage = 0.F;
    sky.night_exposure_ev = 0.F;
    sun.illuminance = 0.F;
    state.night = 1.F;
    state.moon = {.direction = {0.F, 1.F, 0.F}, .illuminance = 1.F};
    auto const night = assets::bake_procedural_sky(sky, sun, state);
    state.moon.illuminance = 0.F;
    state.moon.direction = {0.F, 0.F, 0.F};
    require(assets::bake_procedural_sky(sky, sun, state).pixels == night.pixels,
            "A lunar disc must never add a direct source to the environment bake.");
    auto const night_hdr = assets::procedural_sky_environment(sky, sun, state);
    sky.star_strength = 0.F;
    require(assets::bake_procedural_sky(sky, sun, state).pixels == night.pixels && night.pixels[0] > 0.F,
            "Star visibility must leave the diffuse night background and environment lighting unchanged.");
    EXPECT_EQ(assets::procedural_sky_environment(sky, sun, state), night_hdr);
    sky.star_strength = -1.F;
    EXPECT_THROW(static_cast<void>(assets::procedural_sky_environment(sky, sun, state)), std::invalid_argument);
    sky.star_strength = 0.F;
    sky.night_exposure_ev = 2.F;
    auto const brighter_night = assets::bake_procedural_sky(sky, sun, state);
    require(brighter_night.pixels[0] == 4.F * night.pixels[0], "Two stops of night exposure must quadruple the midnight sky radiance.");
    require(assets::procedural_night_weight(0.F) == 0.F && assets::procedural_night_weight(-0.15F) > 0.F &&
                assets::procedural_night_weight(-0.15F) < 1.F && assets::procedural_night_weight(-0.3F) == 1.F,
            "Night details must fade through twilight rather than switching abruptly at sunset.");
}
} // namespace

TEST(AssetsProceduralAtmosphere, Contracts) {
    auto const start = std::chrono::steady_clock::now();
    absorption_reference();
    higher_orders();
    absorption_monotonicity_and_bounds();
    std::cout << "Analytic ozone transport, higher-order radiometry, ground bounce and atmosphere bounds passed in "
              << std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() << " s.\n";
}

TEST(AssetsProceduralAtmosphere, CloudsAndNight) { clouds_and_night(); }
