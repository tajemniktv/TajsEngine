#pragma once

#include "engine/core/image_pixels.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <vector>

namespace tajs::renderer {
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
    for (unsigned y = 0; y < side; ++y) {
        double r = std::max(.045, double(y) / (side - 1));
        double alpha = r * r;
        auto   smith = [alpha](double z) { return std::sqrt(alpha * alpha + (1 - alpha * alpha) * z * z); };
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
        }
    }
    return table;
}
} // namespace tajs::renderer
