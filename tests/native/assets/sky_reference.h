#pragma once

#include "engine/assets/procedural_sky.h"
#include "engine/core/image_pixels.h"

// Only clear-sky scattering is compared numerically with the GPU. The CPU
// cloud model checks invariants with three noise octaves and its own density
// curve. The GPU uses four octaves and fades distant clouds to mean coverage.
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
