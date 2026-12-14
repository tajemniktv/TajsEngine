#pragma once

#include "engine/assets/procedural_sky.h"
#include "engine/core/image_pixels.h"

// Independent double precision reference for validating the GPU sky.
namespace tajs::assets {
struct ProceduralSkyState {
    ProceduralSkySun moon{.illuminance = 0.0F};
    double           elapsed_hours = 12.0;
    float            night = 0.0F;

    bool operator==(ProceduralSkyState const&) const = default;
};

core::LinearImage bake_procedural_sky(ProceduralSkyParameters const& parameters, ProceduralSkySun const& sun = {},
                                      ProceduralSkyState const& state = {});
} // namespace tajs::assets
