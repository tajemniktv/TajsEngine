#include "engine/core/diagnostics/diagnostics.h"
#include "engine/assets/procedural_sky.h"

#include "engine/platform/hdr_image.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <numbers>
#include <stdexcept>
#include <thread>

namespace tajs::assets {
namespace {
using Vector = std::array<double, 3U>;
constexpr double planet_radius = 6'360'000.0;
constexpr double atmosphere_radius = planet_radius + 80'000.0;
constexpr Vector rayleigh_coefficients{5.802e-6, 13.558e-6, 33.1e-6};
constexpr double mie_scattering = 3.996e-6;
constexpr double mie_extinction = 4.44e-6;
constexpr double cloud_cell_m = 1'600.0;
constexpr double cloud_tile_cells = 256.0;

double smooth_unit(double value) {
    value = std::clamp(value, 0.0, 1.0);
    return value * value * (3.0 - 2.0 * value);
}

double cloud_hash(int x, int z) {
    // The shader uses the same tiled integer hash when obscuring visible bodies.
    auto value = (static_cast<std::uint32_t>(x) & 255U) * 0x8da6b343U ^ (static_cast<std::uint32_t>(z) & 255U) * 0xd8163841U;
    value ^= value >> 16U;
    value *= 0x7feb352dU;
    value ^= value >> 15U;
    return static_cast<double>(value & 65535U) / 65535.0;
}

double cloud_noise(double x, double z) {
    auto const cell_x = static_cast<int>(std::floor(x));
    auto const cell_z = static_cast<int>(std::floor(z));
    auto const tx = smooth_unit(x - cell_x);
    auto const tz = smooth_unit(z - cell_z);
    return std::lerp(std::lerp(cloud_hash(cell_x, cell_z), cloud_hash(cell_x + 1, cell_z), tx),
                     std::lerp(cloud_hash(cell_x, cell_z + 1), cloud_hash(cell_x + 1, cell_z + 1), tx), tz);
}

double dot(Vector const& a, Vector const& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
Vector along(Vector const& origin, Vector const& direction, double distance) {
    return {origin[0] + direction[0] * distance, origin[1] + direction[1] * distance, origin[2] + direction[2] * distance};
}
double length(Vector const& value) { return std::sqrt(dot(value, value)); }
Vector normalized(Vector value) {
    double const scale = length(value);
    if (!(scale > 1e-12) || !std::isfinite(scale)) {
        throw std::invalid_argument("The procedural sky requires a finite nonzero sun direction.");
    }
    for (auto& component : value) {
        component /= scale;
    }
    return value;
}

double sphere_exit(Vector const& origin, Vector const& direction, double radius) {
    double const projected = dot(origin, direction);
    return -projected + std::sqrt(std::max(0.0, projected * projected - dot(origin, origin) + radius * radius));
}

double ground_distance(Vector const& origin, Vector const& direction) {
    double const projected = dot(origin, direction);
    double const discriminant = projected * projected - dot(origin, origin) + planet_radius * planet_radius;
    if (projected >= 0.0 || discriminant < 0.0) {
        return -1.0;
    }
    return -projected - std::sqrt(discriminant);
}

double cloud_opacity(ProceduralSkyParameters const& sky, Vector const& direction, double drift, bool ground_hit) {
    if (sky.cloud_coverage == 0.0F) {
        return 0.0;
    }
    double const eye_radius = planet_radius + sky.observer_altitude_m;
    double const layer_radius = planet_radius + sky.cloud_height_m;
    double const delta = (layer_radius - eye_radius) * (layer_radius + eye_radius);
    double const projected = eye_radius * direction[1];
    double const discriminant = projected * projected + delta;
    if (discriminant <= 0.0 || (delta < 0.0 && projected >= 0.0) || (delta >= 0.0 && ground_hit)) {
        return 0.0;
    }
    double const root = std::sqrt(discriminant);
    double const distance = delta < 0.0 ? -delta / (root - projected) : (projected > 0.0 ? delta / (projected + root) : root - projected);
    double const x = direction[0] * distance / cloud_cell_m + drift;
    double const z = direction[2] * distance / cloud_cell_m + drift;
    double const noise =
        0.62 * cloud_noise(x, z) + 0.27 * cloud_noise(2.0 * x + 17.0, 2.0 * z + 29.0) + 0.11 * cloud_noise(4.0 * x - 11.0, 4.0 * z + 7.0);
    double const density = smooth_unit((noise + sky.cloud_coverage - 0.94) / 0.12);
    double const grazing = std::max(0.20, root / layer_radius);
    return -std::expm1(-4.5 * density / grazing);
}

constexpr Vector ozone_coefficients{0.650e-6, 1.881e-6, 0.085e-6};
constexpr double atmosphere_height = atmosphere_radius - planet_radius;
constexpr double isotropic_phase = 1.0 / (4.0 * std::numbers::pi);

struct MediumSample {
    Vector rayleigh{};
    double mie = 0.0;
    Vector extinction{};
};

MediumSample sample_medium(ProceduralSkyParameters const& parameters, Vector const& position) {
    double const altitude = std::max(0.0, length(position) - planet_radius);
    double const air = parameters.rayleigh_density * std::exp(-altitude / 8000.0);
    double const aerosol = parameters.mie_density * std::exp(-altitude / 1200.0);
    // The ozone profile integrates to 15 km at unit density: a 30 km-wide
    // tent centred at 25 km, following Bruneton (2017) / Hillaire (2020).
    double const ozone = parameters.ozone_density * std::max(0.0, 1.0 - std::abs(altitude - 25'000.0) / 15'000.0);
    MediumSample result;
    result.mie = mie_scattering * aerosol;
    for (unsigned channel = 0U; channel < 3U; ++channel) {
        result.rayleigh[channel] = rayleigh_coefficients[channel] * air;
        result.extinction[channel] = result.rayleigh[channel] + mie_extinction * aerosol + ozone_coefficients[channel] * ozone;
    }
    return result;
}

// Concentrate integration intervals near both ends. Upward ground rays and
// downward high-altitude rays both need to resolve the dense lower atmosphere.
double interval_edge(unsigned index, unsigned count, double distance) {
    double const fraction = static_cast<double>(index) / count;
    return distance * fraction * fraction * (3.0 - 2.0 * fraction);
}

template <unsigned Width, unsigned Height> Vector interpolate(std::array<Vector, Width * Height> const& table, double u, double v) {
    double const   x = std::clamp(u, 0.0, 1.0) * (Width - 1U);
    double const   y = std::clamp(v, 0.0, 1.0) * (Height - 1U);
    unsigned const left = std::min(static_cast<unsigned>(x), Width - 2U);
    unsigned const top = std::min(static_cast<unsigned>(y), Height - 2U);
    Vector         result{};
    for (unsigned channel = 0U; channel < 3U; ++channel) {
        result[channel] = std::lerp(
            std::lerp(table[top * Width + left][channel], table[top * Width + left + 1U][channel], x - left),
            std::lerp(table[(top + 1U) * Width + left][channel], table[(top + 1U) * Width + left + 1U][channel], x - left), y - top);
    }
    return result;
}

struct IntegratedLight {
    Vector radiance{};    // Per unit solar illuminance; no direct sun disc.
    Vector transferred{}; // Dimensionless integral of T * sigma_s along the ray.
};

class AtmosphereTables {
public:
    explicit AtmosphereTables(ProceduralSkyParameters parameters) : parameters_(parameters) {
        // Distance to the top boundary parameterises unoccluded rays. Unlike
        // a uniform zenith-angle grid, this resolves the grazing paths near the
        // horizon without interpolating across the solid planet (Bruneton 2017).
        double const horizon = std::sqrt(atmosphere_radius * atmosphere_radius - planet_radius * planet_radius);
        for (unsigned y = 0U; y < transmittance_height; ++y) {
            double const rho = horizon * y / (transmittance_height - 1U);
            double const radius = std::sqrt(planet_radius * planet_radius + rho * rho);
            Vector const origin{0.0, radius, 0.0};
            double const minimum = atmosphere_radius - radius;
            double const maximum = rho + horizon;
            for (unsigned x = 0U; x < transmittance_width; ++x) {
                double const distance = std::lerp(minimum, maximum, static_cast<double>(x) / (transmittance_width - 1U));
                double const cosine = distance > 0.0
                                          ? std::clamp((atmosphere_radius * atmosphere_radius - radius * radius - distance * distance) /
                                                           (2.0 * radius * distance),
                                                       -1.0, 1.0)
                                          : 1.0;
                Vector const direction{std::sqrt(std::max(0.0, 1.0 - cosine * cosine)), cosine, 0.0};
                Vector       depth{};
                constexpr unsigned samples = 64U;
                for (unsigned sample = 0U; sample < samples; ++sample) {
                    double const start = interval_edge(sample, samples, distance);
                    double const end = interval_edge(sample + 1U, samples, distance);
                    auto const   medium = sample_medium(parameters_, along(origin, direction, (start + end) * 0.5));
                    for (unsigned channel = 0U; channel < 3U; ++channel) {
                        depth[channel] += medium.extinction[channel] * (end - start);
                    }
                }
                auto& entry = transmittance_[y * transmittance_width + x];
                for (unsigned channel = 0U; channel < 3U; ++channel) {
                    entry[channel] = std::exp(-depth[channel]);
                }
            }
        }
        if (!parameters_.multiple_scattering || (parameters_.rayleigh_density == 0.F && parameters_.mie_density == 0.F)) {
            return;
        }
        for (unsigned y = 0U; y < scattering_height; ++y) {
            double const height_fraction = static_cast<double>(y) / (scattering_height - 1U);
            Vector const origin{0.0, planet_radius + 0.01 + height_fraction * height_fraction * (atmosphere_height - 0.02), 0.0};
            for (unsigned x = 0U; x < scattering_width; ++x) {
                double const       signed_fraction = 2.0 * x / (scattering_width - 1U) - 1.0;
                double const       cosine = std::copysign(signed_fraction * signed_fraction, signed_fraction);
                Vector const       light{std::sqrt(std::max(0.0, 1.0 - cosine * cosine)), cosine, 0.0};
                IntegratedLight    total;
                constexpr unsigned directions = 64U;
                for (unsigned sample = 0U; sample < directions; ++sample) {
                    double const up = 1.0 - 2.0 * (static_cast<double>(sample) + 0.5) / directions;
                    double const phi = 2.0 * std::numbers::pi * sample * 0.6180339887498948482;
                    double const horizontal = std::sqrt(std::max(0.0, 1.0 - up * up));
                    Vector const direction{horizontal * std::cos(phi), up, horizontal * std::sin(phi)};
                    auto const   contribution = integrate(origin, direction, light, true, 32U);
                    for (unsigned channel = 0U; channel < 3U; ++channel) {
                        total.radiance[channel] += contribution.radiance[channel] / directions;
                        total.transferred[channel] += contribution.transferred[channel] / directions;
                    }
                }
                auto& entry = scattering_[y * scattering_width + x];
                for (unsigned channel = 0U; channel < 3U; ++channel) {
                    // Hillaire 2020, equations 5-10. The angular average uses
                    // isotropic scattering; higher orders form a geometric sum.
                    // Analytic segment integration keeps the transfer below one.
                    entry[channel] = total.radiance[channel] / std::max(1e-9, 1.0 - total.transferred[channel]);
                }
            }
        }
    }

    bool matches(ProceduralSkyParameters const& other) const {
        return parameters_.rayleigh_density == other.rayleigh_density && parameters_.mie_density == other.mie_density &&
               parameters_.mie_anisotropy == other.mie_anisotropy && parameters_.ozone_density == other.ozone_density &&
               parameters_.ground_albedo == other.ground_albedo && parameters_.multiple_scattering == other.multiple_scattering;
    }

    IntegratedLight integrate(Vector const& origin, Vector const& view, Vector const& light, bool isotropic, unsigned samples) const {
        double const ground = ground_distance(origin, view);
        double const distance = ground >= 0.0 ? ground : sphere_exit(origin, view, atmosphere_radius);
        double const mu = std::clamp(dot(view, light), -1.0, 1.0);
        double const rayleigh_phase = isotropic ? isotropic_phase : 3.0 * (1.0 + mu * mu) / (16.0 * std::numbers::pi);
        double const g = parameters_.mie_anisotropy;
        double const mie_phase = isotropic
                                     ? isotropic_phase
                                     : (1.0 - g * g) / (4.0 * std::numbers::pi * std::pow(std::max(1e-6, 1.0 + g * g - 2.0 * g * mu), 1.5));
        Vector       throughput{1.0, 1.0, 1.0};
        IntegratedLight result;
        for (unsigned sample = 0U; sample < samples; ++sample) {
            double const start = interval_edge(sample, samples, distance);
            double const end = interval_edge(sample + 1U, samples, distance);
            auto const   position = along(origin, view, (start + end) * 0.5);
            auto const   medium = sample_medium(parameters_, position);
            auto const   sun_transmittance = transmittance_to_sun(position, light);
            Vector const multiple = parameters_.multiple_scattering && !isotropic ? multiple_scattering(position, light) : Vector{};
            for (unsigned channel = 0U; channel < 3U; ++channel) {
                double const extinction = medium.extinction[channel];
                double const optical_depth = extinction * (end - start);
                double const step_transmittance = std::exp(-optical_depth);
                double const weight = extinction > 0.0 ? -std::expm1(-optical_depth) / extinction : end - start;
                double const scattering = medium.rayleigh[channel] + medium.mie;
                double const source = sun_transmittance[channel] * (medium.rayleigh[channel] * rayleigh_phase + medium.mie * mie_phase) +
                                      scattering * multiple[channel];
                result.radiance[channel] += throughput[channel] * source * weight;
                result.transferred[channel] += throughput[channel] * scattering * weight;
                throughput[channel] *= step_transmittance;
            }
        }
        if (ground >= 0.0) {
            auto const   position = along(origin, view, ground);
            auto const   normal = normalized(position);
            double const cosine = std::max(0.0, dot(normal, light));
            auto const   sun_transmittance = transmittance_to_sun(along(position, normal, 0.01), light);
            for (unsigned channel = 0U; channel < 3U; ++channel) {
                result.radiance[channel] +=
                    throughput[channel] * parameters_.ground_albedo[channel] * cosine * sun_transmittance[channel] / std::numbers::pi;
            }
        }
        return result;
    }

private:
    Vector transmittance_to_sun(Vector const& position, Vector const& light) const {
        if (ground_distance(position, light) >= 0.0) {
            return {};
        }
        double const radius = std::clamp(length(position), planet_radius, atmosphere_radius);
        double const horizon = std::sqrt(atmosphere_radius * atmosphere_radius - planet_radius * planet_radius);
        double const rho = std::sqrt(std::max(0.0, radius * radius - planet_radius * planet_radius));
        double const distance = sphere_exit(position, light, atmosphere_radius);
        double const minimum = atmosphere_radius - radius;
        double const maximum = rho + horizon;
        return interpolate<transmittance_width, transmittance_height>(transmittance_, (distance - minimum) / (maximum - minimum),
                                                                      rho / horizon);
    }

    Vector multiple_scattering(Vector const& position, Vector const& light) const {
        double const radius = length(position);
        double const cosine = std::clamp(dot(position, light) / radius, -1.0, 1.0);
        double const u = 0.5 + 0.5 * std::copysign(std::sqrt(std::abs(cosine)), cosine);
        double const v = std::sqrt(std::clamp((radius - planet_radius - 0.01) / (atmosphere_height - 0.02), 0.0, 1.0));
        return interpolate<scattering_width, scattering_height>(scattering_, u, v);
    }

    static constexpr unsigned                                      transmittance_width = 256U, transmittance_height = 64U;
    static constexpr unsigned                                      scattering_width = 32U, scattering_height = 32U;
    ProceduralSkyParameters                                        parameters_;
    std::array<Vector, transmittance_width * transmittance_height> transmittance_{};
    std::array<Vector, scattering_width * scattering_height>       scattering_{};
};

std::shared_ptr<AtmosphereTables const> atmosphere_tables(ProceduralSkyParameters const& parameters) {
    static std::mutex                                           mutex;
    static std::vector<std::shared_ptr<AtmosphereTables const>> cache;
    {
        std::lock_guard lock(mutex);
        for (auto const& item : cache) {
            if (item->matches(parameters)) {
                return item;
            }
        }
    }
    auto            result = std::make_shared<AtmosphereTables const>(parameters);
    std::lock_guard lock(mutex);
    // Retain only three atmospheric setups. Sun direction/intensity, image
    // resolution and observer altitude reuse these tables without rebuilding.
    if (cache.size() == 3U) {
        cache.erase(cache.begin());
    }
    cache.push_back(result);
    return result;
}
} // namespace

void validate_procedural_sky(ProceduralSkyParameters const& parameters) {
    auto const in_range = [](float value, float minimum, float maximum) {
        return std::isfinite(value) && value >= minimum && value <= maximum;
    };
    if (!in_range(parameters.rayleigh_density, 0.0F, 20.0F) || !in_range(parameters.mie_density, 0.0F, 20.0F) ||
        !in_range(parameters.ozone_density, 0.0F, 20.0F) || !in_range(parameters.mie_anisotropy, 0.0F, 0.95F) ||
        !in_range(parameters.observer_altitude_m, 0.01F, 70'000.0F) || !in_range(parameters.cloud_coverage, 0.0F, 1.0F) ||
        !in_range(parameters.cloud_height_m, 100.0F, 15'000.0F) || !in_range(parameters.cloud_drift_mps, -100.0F, 100.0F) ||
        !in_range(parameters.star_strength, 0.0F, 16.0F) || !in_range(parameters.night_exposure_ev, -8.0F, 12.0F) ||
        !std::ranges::all_of(parameters.ground_albedo, [&](float value) { return in_range(value, 0.0F, 1.0F); }) ||
        parameters.width < 16U || parameters.width > 1024U || parameters.height < 8U || parameters.height > 512U) {
        throw std::invalid_argument("Procedural sky parameters are outside their finite supported ranges.");
    }
}

ProceduralSkyParameters procedural_sky_bake_key(ProceduralSkyParameters parameters) {
    parameters.star_strength = 0.0F;
    return parameters;
}

float procedural_night_weight(float sun_altitude_sine) { return static_cast<float>(smooth_unit((-0.08 - sun_altitude_sine) / 0.18)); }

float procedural_cloud_drift(float speed_mps, double elapsed_hours) {
    constexpr double meters_to_cells = 1.0 / (cloud_cell_m * std::numbers::sqrt2);
    return static_cast<float>(std::fmod(speed_mps * (elapsed_hours * 3600.0) * meters_to_cells, cloud_tile_cells));
}

core::LinearImage bake_procedural_sky(ProceduralSkyParameters const& parameters, ProceduralSkySun const& sun,
                                      ProceduralSkyState const& state) {
    TAJS_PROFILE_SCOPE_CATEGORY("Sky.Bake", tajs::diagnostics::Category::Asset);
    validate_procedural_sky(parameters);
    auto const color_for = [](ProceduralSkySun const& light) -> Vector {
        if (!std::isfinite(light.illuminance) || light.illuminance < 0.0F || light.illuminance > 1e9F ||
            !std::ranges::all_of(light.color, [](float value) { return std::isfinite(value) && value >= 0.0F; })) {
            throw std::invalid_argument("The procedural sky requires finite nonnegative directional lights.");
        }
        double const luminance = std::max(1e-12, 0.2126 * light.color[0] + 0.7152 * light.color[1] + 0.0722 * light.color[2]);
        double const exposure = light.illuminance / luminance;
        return {light.color[0] * exposure, light.color[1] * exposure, light.color[2] * exposure};
    };
    if (!std::isfinite(state.elapsed_hours) || std::abs(state.elapsed_hours) > 1e9 || !std::isfinite(state.night) || state.night < 0.0F ||
        state.night > 1.0F) {
        throw std::invalid_argument("The procedural sky requires a finite clock and twilight weight.");
    }
    auto const   light = normalized({sun.direction[0], sun.direction[1], sun.direction[2]});
    auto const   moon = state.moon.illuminance > 0.0F
                            ? normalized({state.moon.direction[0], state.moon.direction[1], state.moon.direction[2]})
                            : Vector{0.0, 1.0, 0.0};
    auto         sun_color = color_for(sun);
    auto const   moon_color = color_for(state.moon);
    double const daylight = 1.0 - smooth_unit((state.night - 0.8) / 0.2);
    for (auto& channel : sun_color) {
        channel *= daylight;
    }
    bool const        sun_scattering = sun.illuminance > 0.0F && state.night < 1.0F;
    bool const        moon_scattering = state.moon.illuminance > 0.0F;
    core::LinearImage image{.width = parameters.width,
                            .height = parameters.height,
                            .pixels = std::vector<float>(static_cast<std::size_t>(parameters.width) * parameters.height * 4U)};
    auto const        tables = sun_scattering || moon_scattering ? atmosphere_tables(parameters) : nullptr;
    Vector const      origin{0.0, planet_radius + parameters.observer_altitude_m, 0.0};
    double const      drift = procedural_cloud_drift(parameters.cloud_drift_mps, state.elapsed_hours);
    double const      cloud_daylight = smooth_unit((light[1] + 0.07) / 0.30);
    double const      cloud_moonlight = smooth_unit((moon[1] + 0.03) / 0.30);
    double const      night_exposure = std::exp2(parameters.night_exposure_ev * state.night);
    auto const        samples = static_cast<std::size_t>(parameters.width) * parameters.height;
    unsigned const    lanes = tables && samples >= 16'384U ? std::clamp(std::thread::hardware_concurrency(), 1U, 4U) : 1U;
    // Interleave latitude rows to distribute expensive near-horizon rays. Each
    // pixel keeps the same integration order and is written by only one lane.
    auto const integrate_rows = [&](unsigned first_row) {
        for (unsigned y = first_row; y < parameters.height; y += lanes) {
            double const theta = (static_cast<double>(y) + 0.5) / parameters.height * std::numbers::pi;
            double const vertical = std::cos(theta), horizontal = std::sin(theta);
            for (unsigned x = 0U; x < parameters.width; ++x) {
                double const phi = ((static_cast<double>(x) + 0.5) / parameters.width - 0.5) * 2.0 * std::numbers::pi;
                Vector const direction{std::sin(phi) * horizontal, vertical, -std::cos(phi) * horizontal};
                auto const   solar = sun_scattering ? tables->integrate(origin, direction, light, false, 48U).radiance : Vector{};
                auto const   lunar = moon_scattering ? tables->integrate(origin, direction, moon, false, 32U).radiance : Vector{};
                auto*        pixel = image.pixels.data() + (static_cast<std::size_t>(y) * parameters.width + x) * 4U;
                bool const   ground_hit =
                    (state.night > 0.0F || parameters.cloud_coverage > 0.0F) && ground_distance(origin, direction) >= 0.0;
                double const cloud = cloud_opacity(parameters, direction, drift, ground_hit);
                double const sun_glow =
                    cloud > 0.0 ? cloud_daylight * (0.18 + 0.18 * std::pow(std::max(0.0, dot(direction, light)), 6.0)) : 0.0;
                constexpr Vector night_zenith{0.00028, 0.00040, 0.00066};
                constexpr Vector night_horizon{0.00060, 0.00056, 0.00057};
                double const     night_weight = ground_hit ? 0.0 : state.night;
                for (unsigned channel = 0U; channel < 3U; ++channel) {
                    double const night =
                        night_weight * std::lerp(night_horizon[channel], night_zenith[channel], std::clamp(vertical, 0.0, 1.0));
                    double const sky =
                        std::max(0.0, solar[channel]) * sun_color[channel] + std::max(0.0, lunar[channel]) * moon_color[channel] + night;
                    double const cloud_radiance =
                        sun_glow * sun_color[channel] + 0.22 * cloud_moonlight * moon_color[channel] + 0.28 * night;
                    pixel[channel] = static_cast<float>(night_exposure * std::lerp(sky, cloud_radiance, cloud));
                }
                pixel[3] = 1.0F;
            }
        }
    };
    {
        std::vector<std::jthread> workers;
        workers.reserve(lanes - 1U);
        for (unsigned lane = 1U; lane < lanes; ++lane) {
            workers.emplace_back(integrate_rows, lane);
        }
        integrate_rows(0U);
    }
    return image;
}

std::shared_ptr<std::vector<std::uint8_t> const> procedural_sky_environment(ProceduralSkyParameters const& parameters,
                                                                            ProceduralSkySun const& sun, ProceduralSkyState const& state) {
    validate_procedural_sky(parameters);
    auto const key = procedural_sky_bake_key(parameters);
    struct CachedSky {
        ProceduralSkyParameters                        key;
        ProceduralSkySun                               sun;
        ProceduralSkyState                             state;
        std::weak_ptr<std::vector<std::uint8_t> const> image;
    };
    static std::mutex             mutex;
    static std::vector<CachedSky> cache;
    {
        std::lock_guard lock(mutex);
        std::erase_if(cache, [](auto const& item) { return item.image.expired(); });
        for (auto const& item : cache) {
            if (item.key == key && item.sun == sun && item.state == state) {
                if (auto image = item.image.lock()) {
                    return image;
                }
            }
        }
    }
    auto image =
        std::make_shared<std::vector<std::uint8_t> const>(platform::encode_radiance_hdr(bake_procedural_sky(parameters, sun, state)));
    std::lock_guard lock(mutex);
    cache.push_back({.key = key, .sun = sun, .state = state, .image = image});
    return image;
}
} // namespace tajs::assets
