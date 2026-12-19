#pragma once

#include "engine/core/image_pixels.h"
#include "engine/core/tasks.h"
#include <atomic>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <vector>

namespace tajs::renderer {
// At V=N the visible-normal law reduces to projected GGX. For a uniform
// disk with squared radius u, stretch the two axes and normalize H.
// Only u < 1/(1+k) reflects above the horizon. The remaining integrand is
// Smith G1(L) times each Schlick basis function. Use quadrant symmetry.
inline std::array<double, 2> normal_ggx_weights(double ax, double ay) {
    constexpr unsigned angles = 20, radial = 48;
    double             base = 0, edge = 0;
    for (unsigned j = 0; j < angles; ++j) {
        double c = std::cos((j + .5) * std::numbers::pi / (2 * angles));
        double x2 = ax * ax * c * c, y2 = ay * ay * (1 - c * c);
        double k = x2 + y2, projected = ax * ax * x2 + ay * ay * y2;
        for (unsigned i = 0; i < radial; ++i) {
            double t = (i + .5) / radial;
            double u = (1 - t * t) / (1 + k);
            double inv = 1 / (1 - u + k * u);
            double nh2 = (1 - u) * inv, nl = 2 * nh2 - 1;
            double g = 2 * nl / (nl + std::sqrt(nl * nl + 4 * nh2 * u * inv * projected));
            double f = 1 - std::sqrt(nh2), grazing = f * f * f * f * f;
            double weight = g * 2 * t / ((1 + k) * radial * angles);
            base += weight * (1 - grazing);
            edge += weight * grazing;
        }
    }
    return {base, edge};
}
// Integrate the two Schlick basis functions against height-correlated
// Smith GGX. Sample half vectors by stretching a hemisphere by alpha.
// For h = normalize(alpha*sin(t)*cos(p), alpha*sin(t)*sin(p), cos(t)),
// D(h) dOmega_h = length(unnormalized h) * sin(t) dt dp / pi.
// Reflection contributes a further Jacobian of 4 V.H.
inline core::LinearImage integrate_environment_ggx() {
    constexpr unsigned          side = 65, polar = 96, azimuth = 64;
    constexpr double            pi = std::numbers::pi;
    core::LinearImage           table{.width = side, .height = side, .pixels = std::vector<float>(side * side * 4)};
    std::array<double, azimuth> cosine{};
    for (unsigned j = 0; j < azimuth; ++j)
        cosine[j] = std::cos(pi * (j + .5) / azimuth);
    std::atomic_uint next{};
    core::parallel_invoke(8, [&] {
        for (unsigned y = next.fetch_add(1, std::memory_order_relaxed); y < side; y = next.fetch_add(1, std::memory_order_relaxed)) {
            double     r = std::max(.045, double(y) / (side - 1));
            double     alpha = r * r;
            auto const isotropic = normal_ggx_weights(alpha, alpha);
            auto       smith = [alpha](double z) { return std::sqrt(alpha * alpha + (1 - alpha * alpha) * z * z); };
            for (unsigned x = 0; x < side; ++x) {
                double nv = std::pow(double(x) / (side - 1), 2);
                double vx = std::sqrt(1 - nv * nv);
                double gv = smith(nv);
                double base = 0, edge = 0;
                for (unsigned i = 0; i < polar; ++i) {
                    // Concentrate half vectors near the horizon for grazing views.
                    double u = (i + .5) / polar;
                    double theta = .5 * pi * (1 - u * u);
                    double sine = std::sin(theta), z = std::cos(theta), radius = alpha * sine;
                    double len = std::sqrt(radius * radius + z * z);
                    double nh = z / len;
                    double area = 2 * u * pi * len * sine / (polar * azimuth);
                    for (double c : cosine) {
                        double vh = (nv * z + vx * radius * c) / len;
                        double nl = 2 * vh * nh - nv;
                        if (nl <= 0)
                            continue;
                        double weight = area * 2 * vh * nl / (nl * gv + nv * smith(nl));
                        double f = 1 - vh;
                        double grazing = f * f * f * f * f;
                        base += weight * (1 - grazing);
                        edge += weight * grazing;
                    }
                }
                auto index = 4 * (y * side + x);
                // A unit Fresnel lobe has at most unit reflectance. Bound the
                // finite angular quadrature overshoot at grazing incidence.
                double const mass = std::max(1., base + edge);
                table.pixels[index] = float(base / mass);
                table.pixels[index + 1] = float(edge / mass);
                // BA stores the signed normal-view correction by anisotropy
                // strength instead of view cosine. Subtract on the same grid
                // for continuity as the stretch tends to zero.
                double strength = double(x) / (side - 1);
                auto   stretched = normal_ggx_weights(std::lerp(alpha, 1., strength * strength), alpha);
                table.pixels[index + 2] = float(stretched[0] - isotropic[0]);
                table.pixels[index + 3] = float(stretched[1] - isotropic[1]);
            }
        }
    });
    return table;
}
} // namespace tajs::renderer
