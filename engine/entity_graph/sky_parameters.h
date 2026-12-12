#pragma once

#include <array>

namespace tajs::scene {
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

void validate_procedural_sky(ProceduralSkyParameters const& parameters);
} // namespace tajs::scene
