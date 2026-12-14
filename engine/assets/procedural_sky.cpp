#include "engine/assets/procedural_sky.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace tajs::assets {
namespace {
constexpr double cloud_cell_m = 1'600.0;
constexpr double cloud_tile_cells = 256.0;

double smooth_unit(double value) {
    value = std::clamp(value, 0.0, 1.0);
    return value * value * (3.0 - 2.0 * value);
}

}
float procedural_night_weight(float sun_altitude_sine) { return static_cast<float>(smooth_unit((-0.08 - sun_altitude_sine) / 0.18)); }

float procedural_cloud_drift(float speed_mps, double elapsed_hours) {
    constexpr double meters_to_cells = 1.0 / (cloud_cell_m * std::numbers::sqrt2);
    return static_cast<float>(std::fmod(speed_mps * (elapsed_hours * 3600.0) * meters_to_cells, cloud_tile_cells));
}

} // namespace tajs::assets
