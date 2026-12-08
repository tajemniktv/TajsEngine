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

    bool operator==(ProceduralSkyParameters const&) const = default;
};

struct ProceduralSkySun {
    std::array<float, 3U> direction{-0.62F, 0.95F, -0.48F};
    std::array<float, 3U> color{1.0F, 1.0F, 1.0F};
    float                 illuminance = 3.0F;

    bool operator==(ProceduralSkySun const&) const = default;
};

void validate_procedural_sky(ProceduralSkyParameters const& parameters);
// RGB Rayleigh/Mie scattering, ozone absorption, and optional isotropic
// higher-order scattering above spherical ground. The direct solar disc is
// excluded: the scene sun owns it. This bakes a distant environment, not fog
// between the camera and nearby surfaces.
core::LinearImage bake_procedural_sky(ProceduralSkyParameters const& parameters, ProceduralSkySun const& sun = {});
std::shared_ptr<std::vector<std::uint8_t> const> procedural_sky_environment(ProceduralSkyParameters const& parameters,
                                                                            ProceduralSkySun const&        sun = {});
} // namespace tajs::assets
