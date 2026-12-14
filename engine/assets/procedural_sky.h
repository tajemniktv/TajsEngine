#pragma once

#include "engine/entity_graph/sky_parameters.h"

#include <array>

namespace tajs::assets {
using scene::ProceduralSkyParameters;
using scene::validate_procedural_sky;

struct ProceduralSkySun {
    std::array<float, 3U> direction{-0.62F, 0.95F, -0.48F};
    std::array<float, 3U> color{1.0F, 1.0F, 1.0F};
    float                 illuminance = 3.0F;

    bool operator==(ProceduralSkySun const&) const = default;
};

float procedural_night_weight(float sun_altitude_sine);
float procedural_cloud_drift(float speed_mps, double elapsed_hours);
} // namespace tajs::assets
