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

std::array<double, 2U> density(Vector const& position) {
    double const altitude = std::max(0.0, length(position) - planet_radius);
    return {std::exp(-altitude / 8000.0), std::exp(-altitude / 1200.0)};
}

std::array<double, 2U> optical_depth(Vector const& position, Vector const& direction, double distance) {
    constexpr unsigned     samples = 12U;
    double const           step = distance / samples;
    std::array<double, 2U> result{};
    for (unsigned sample = 0U; sample < samples; ++sample) {
        auto const value = density(along(position, direction, (static_cast<double>(sample) + 0.5) * step));
        result[0] += value[0] * step;
        result[1] += value[1] * step;
    }
    return result;
}

Vector sky_radiance(ProceduralSkyParameters const& parameters, ProceduralSkySun const& sun, Vector const& light, Vector const& view) {
    Vector const origin{0.0, planet_radius + parameters.observer_altitude_m, 0.0};
    double       distance = sphere_exit(origin, view, atmosphere_radius);
    double const ground = ground_distance(origin, view);
    if (ground >= 0.0) {
        distance = std::min(distance, ground);
    }
    constexpr unsigned     samples = 24U;
    double const           step = distance / samples;
    double const           mu = std::clamp(dot(view, light), -1.0, 1.0);
    double const           rayleigh_phase = 3.0 * (1.0 + mu * mu) / (16.0 * std::numbers::pi);
    double const           g = parameters.mie_anisotropy;
    double const           mie_phase = (1.0 - g * g) / (4.0 * std::numbers::pi * std::pow(std::max(1e-6, 1.0 + g * g - 2.0 * g * mu), 1.5));
    std::array<double, 2U> view_depth{};
    Vector                 radiance{};
    double const           color_luminance = std::max(1e-12, 0.2126 * sun.color[0] + 0.7152 * sun.color[1] + 0.0722 * sun.color[2]);
    for (unsigned sample = 0U; sample < samples; ++sample) {
        auto const position = along(origin, view, (static_cast<double>(sample) + 0.5) * step);
        auto const local_density = density(position);
        view_depth[0] += 0.5 * local_density[0] * step;
        view_depth[1] += 0.5 * local_density[1] * step;
        if (ground_distance(position, light) < 0.0) {
            auto const sun_depth = optical_depth(position, light, sphere_exit(position, light, atmosphere_radius));
            for (unsigned channel = 0U; channel < 3U; ++channel) {
                double const rayleigh = rayleigh_coefficients[channel] * parameters.rayleigh_density;
                double const mie = mie_scattering * parameters.mie_density;
                double const attenuation = std::exp(-rayleigh * (view_depth[0] + sun_depth[0]) -
                                                    mie_extinction * parameters.mie_density * (view_depth[1] + sun_depth[1]));
                double const scattering = rayleigh * local_density[0] * rayleigh_phase + mie * local_density[1] * mie_phase;
                radiance[channel] += attenuation * scattering * step * sun.illuminance * sun.color[channel] / color_luminance;
            }
        }
        view_depth[0] += 0.5 * local_density[0] * step;
        view_depth[1] += 0.5 * local_density[1] * step;
    }
    if (ground >= 0.0) {
        auto const   point = along(origin, view, ground);
        auto const   normal = normalized(point);
        double const cosine = std::max(0.0, dot(normal, light));
        if (cosine > 0.0) {
            auto const lifted = along(point, normal, 0.01);
            auto const sun_depth = optical_depth(lifted, light, sphere_exit(lifted, light, atmosphere_radius));
            for (unsigned channel = 0U; channel < 3U; ++channel) {
                double const attenuation =
                    std::exp(-rayleigh_coefficients[channel] * parameters.rayleigh_density * (view_depth[0] + sun_depth[0]) -
                             mie_extinction * parameters.mie_density * (view_depth[1] + sun_depth[1]));
                radiance[channel] += parameters.ground_albedo[channel] * cosine * sun.illuminance * sun.color[channel] /
                                     (std::numbers::pi * color_luminance) * attenuation;
            }
        }
    }
    return radiance;
}
} // namespace

void validate_procedural_sky(ProceduralSkyParameters const& parameters) {
    auto const in_range = [](float value, float minimum, float maximum) {
        return std::isfinite(value) && value >= minimum && value <= maximum;
    };
    if (!in_range(parameters.rayleigh_density, 0.0F, 20.0F) || !in_range(parameters.mie_density, 0.0F, 20.0F) ||
        !in_range(parameters.mie_anisotropy, 0.0F, 0.95F) || !in_range(parameters.observer_altitude_m, 0.01F, 70'000.0F) ||
        !std::ranges::all_of(parameters.ground_albedo, [&](float value) { return in_range(value, 0.0F, 1.0F); }) ||
        parameters.width < 16U || parameters.width > 1024U || parameters.height < 8U || parameters.height > 512U) {
        throw std::invalid_argument("Procedural sky parameters are outside their finite supported ranges.");
    }
}

core::LinearImage bake_procedural_sky(ProceduralSkyParameters const& parameters, ProceduralSkySun const& sun) {
    validate_procedural_sky(parameters);
    if (!std::isfinite(sun.illuminance) || sun.illuminance < 0.0F || sun.illuminance > 1e9F ||
        !std::ranges::all_of(sun.color, [](float value) { return std::isfinite(value) && value >= 0.0F; })) {
        throw std::invalid_argument("The procedural sky requires a finite nonnegative directional light.");
    }
    auto const        light = normalized({sun.direction[0], sun.direction[1], sun.direction[2]});
    core::LinearImage image{.width = parameters.width,
                            .height = parameters.height,
                            .pixels = std::vector<float>(static_cast<std::size_t>(parameters.width) * parameters.height * 4U)};
    for (unsigned y = 0U; y < parameters.height; ++y) {
        double const theta = (static_cast<double>(y) + 0.5) / parameters.height * std::numbers::pi;
        for (unsigned x = 0U; x < parameters.width; ++x) {
            double const phi = ((static_cast<double>(x) + 0.5) / parameters.width - 0.5) * 2.0 * std::numbers::pi;
            Vector const direction{std::sin(phi) * std::sin(theta), std::cos(theta), -std::cos(phi) * std::sin(theta)};
            auto const   radiance = sky_radiance(parameters, sun, light, direction);
            auto*        pixel = image.pixels.data() + (static_cast<std::size_t>(y) * parameters.width + x) * 4U;
            for (unsigned channel = 0U; channel < 3U; ++channel) {
                pixel[channel] = static_cast<float>(std::max(0.0, radiance[channel]));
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
    std::lock_guard               lock(mutex);
    std::erase_if(cache, [](auto const& item) { return item.image.expired(); });
    for (auto const& item : cache) {
        if (item.parameters == parameters && item.sun == sun) {
            if (auto image = item.image.lock()) {
                return image;
            }
        }
    }
    auto image = std::make_shared<std::vector<std::uint8_t> const>(platform::encode_radiance_hdr(bake_procedural_sky(parameters, sun)));
    cache.push_back({.parameters = parameters, .sun = sun, .image = image});
    return image;
}
} // namespace tajs::assets
