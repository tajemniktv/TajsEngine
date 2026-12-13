#pragma once

#include "engine/core/image_pixels.h"
#include "engine/entity_graph/sky_parameters.h"

#include <array>
#include <memory>
#include <stop_token>

namespace tajs::assets {
using scene::ProceduralSkyParameters;
using scene::validate_procedural_sky;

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

// Star intensity belongs to the camera shader. Keep the authored recipe for
// validation and display when comparing the inputs to the HDR product.
ProceduralSkyParameters procedural_sky_bake_key(ProceduralSkyParameters parameters);
float procedural_night_weight(float sun_altitude_sine);
float procedural_cloud_drift(float speed_mps, double elapsed_hours);
// Distant environment transport includes atmospheric scattering and clouds.
// The camera shader adds the visible discs and stars separately.
core::LinearImage bake_procedural_sky(ProceduralSkyParameters const& parameters, ProceduralSkySun const& sun = {},
                                      ProceduralSkyState const& state = {});
// A canceled background bake may return no image. Partial rows are never encoded or cached.
std::shared_ptr<std::vector<std::uint8_t> const> procedural_sky_environment(ProceduralSkyParameters const& parameters,
                                                                            ProceduralSkySun const&        sun = {},
                                                                            ProceduralSkyState const&      state = {},
                                                                            std::stop_token                stop = {});
} // namespace tajs::assets
