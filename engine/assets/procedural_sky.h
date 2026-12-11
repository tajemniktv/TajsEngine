#pragma once

#include "engine/core/image_pixels.h"

#include <array>
#include <memory>

namespace tajs::assets {
struct ProceduralSkyParameters {
    float                 rayleigh_density = 1.0F;
    float                 mie_density = 1.0F;
    float                 mie_anisotropy = 0.8F;
    float                 observer_altitude_m = 2.0F;
    std::array<float, 3U> ground_albedo{0.2F, 0.2F, 0.2F};
    unsigned              width = 256U;
    unsigned              height = 128U;
    float                 ozone_density = 1.0F;
    bool                  multiple_scattering = true;
    float                 cloud_coverage = 0.0F;
    float                 cloud_height_m = 2'200.0F;
    float                 cloud_drift_mps = 8.0F;
    float                 star_strength = 1.0F;
    float                 night_exposure_ev = 0.0F;

    bool operator==(ProceduralSkyParameters const&) const = default;
};

struct ProceduralSkySun {
    std::array<float, 3U> direction{-0.62F, 0.95F, -0.48F};
    std::array<float, 3U> color{1.0F, 1.0F, 1.0F};
    float                 illuminance = 3.0F;

    bool operator==(ProceduralSkySun const&) const = default;
};

struct ProceduralSkyState {
    ProceduralSkySun moon{.illuminance = 0.0F};
    double           elapsed_hours = 12.0;
    float            night = 0.0F;

    bool operator==(ProceduralSkyState const&) const = default;
};

void validate_procedural_sky(ProceduralSkyParameters const& parameters);
// Star intensity belongs to the camera shader. Keep the authored recipe for
// validation and display when comparing the inputs to the HDR product.
ProceduralSkyParameters procedural_sky_bake_key(ProceduralSkyParameters parameters);
float procedural_night_weight(float sun_altitude_sine);
float procedural_cloud_drift(float speed_mps, double elapsed_hours);
// Distant environment transport includes atmospheric scattering and clouds.
// The camera shader adds the visible discs and stars separately.
core::LinearImage bake_procedural_sky(ProceduralSkyParameters const& parameters, ProceduralSkySun const& sun = {},
                                      ProceduralSkyState const& state = {});
std::shared_ptr<std::vector<std::uint8_t> const> procedural_sky_environment(ProceduralSkyParameters const& parameters,
                                                                            ProceduralSkySun const&        sun = {},
                                                                            ProceduralSkyState const&      state = {});
} // namespace tajs::assets
