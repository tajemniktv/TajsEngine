#include "engine/core/diagnostics/diagnostics.h"
#include "engine/assets/procedural_sky.h"

#include "engine/platform/hdr_image.h"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <numbers>
#include <stdexcept>

namespace tajs::assets {
namespace {
using Vector = std::array<double, 3U>;
constexpr double planet_radius = 6'360'000.0;
constexpr double atmosphere_radius = planet_radius + 80'000.0;
constexpr Vector rayleigh_coefficients{5.802e-6, 13.558e-6, 33.1e-6};
constexpr double mie_scattering = 3.996e-6;
constexpr double mie_extinction = 4.44e-6;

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
        !in_range(parameters.observer_altitude_m, 0.01F, 70'000.0F) ||
        !std::ranges::all_of(parameters.ground_albedo, [&](float value) { return in_range(value, 0.0F, 1.0F); }) ||
        parameters.width < 16U || parameters.width > 1024U || parameters.height < 8U || parameters.height > 512U) {
        throw std::invalid_argument("Procedural sky parameters are outside their finite supported ranges.");
    }
}

core::LinearImage bake_procedural_sky(ProceduralSkyParameters const& parameters, ProceduralSkySun const& sun) {
    TAJS_PROFILE_SCOPE_CATEGORY("Sky.Bake", tajs::diagnostics::Category::Asset);
    validate_procedural_sky(parameters);
    if (!std::isfinite(sun.illuminance) || sun.illuminance < 0.0F || sun.illuminance > 1e9F ||
        !std::ranges::all_of(sun.color, [](float value) { return std::isfinite(value) && value >= 0.0F; })) {
        throw std::invalid_argument("The procedural sky requires a finite nonnegative directional light.");
    }
    auto const        light = normalized({sun.direction[0], sun.direction[1], sun.direction[2]});
    core::LinearImage image{.width = parameters.width,
                            .height = parameters.height,
                            .pixels = std::vector<float>(static_cast<std::size_t>(parameters.width) * parameters.height * 4U)};
    auto const        tables = atmosphere_tables(parameters);
    Vector const      origin{0.0, planet_radius + parameters.observer_altitude_m, 0.0};
    double const      color_luminance = std::max(1e-12, 0.2126 * sun.color[0] + 0.7152 * sun.color[1] + 0.0722 * sun.color[2]);
    for (unsigned y = 0U; y < parameters.height; ++y) {
        double const theta = (static_cast<double>(y) + 0.5) / parameters.height * std::numbers::pi;
        for (unsigned x = 0U; x < parameters.width; ++x) {
            double const phi = ((static_cast<double>(x) + 0.5) / parameters.width - 0.5) * 2.0 * std::numbers::pi;
            Vector const direction{std::sin(phi) * std::sin(theta), std::cos(theta), -std::cos(phi) * std::sin(theta)};
            auto const   radiance = tables->integrate(origin, direction, light, false, 48U).radiance;
            auto*        pixel = image.pixels.data() + (static_cast<std::size_t>(y) * parameters.width + x) * 4U;
            for (unsigned channel = 0U; channel < 3U; ++channel) {
                pixel[channel] =
                    static_cast<float>(std::max(0.0, radiance[channel]) * sun.illuminance * sun.color[channel] / color_luminance);
            }
            pixel[3] = 1.0F;
        }
    }
    return image;
}

std::shared_ptr<std::vector<std::uint8_t> const> procedural_sky_environment(ProceduralSkyParameters const& parameters,
                                                                            ProceduralSkySun const&        sun) {
    struct CachedSky {
        ProceduralSkyParameters                        parameters;
        ProceduralSkySun                               sun;
        std::weak_ptr<std::vector<std::uint8_t> const> image;
    };
    static std::mutex             mutex;
    static std::vector<CachedSky> cache;
    {
        std::lock_guard lock(mutex);
        std::erase_if(cache, [](auto const& item) { return item.image.expired(); });
        for (auto const& item : cache) {
            if (item.parameters == parameters && item.sun == sun) {
                if (auto image = item.image.lock()) {
                    return image;
                }
            }
        }
    }
    auto image = std::make_shared<std::vector<std::uint8_t> const>(platform::encode_radiance_hdr(bake_procedural_sky(parameters, sun)));
    std::lock_guard lock(mutex);
    cache.push_back({.parameters = parameters, .sun = sun, .image = image});
    return image;
}
} // namespace tajs::assets
