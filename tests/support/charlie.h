#pragma once

#include <cmath>
#include <numbers>

namespace tajs::test {
// Smith Lambda is the back-facing projected microfacet area divided by
// the signed area. Integrate the Charlie density over polar angle, with
// the negative part of the azimuthal cosine integrated analytically.
inline double charlie_lambda(double mu, double roughness = 1.) {
    constexpr unsigned steps = 256;
    double const       n = 1 / (roughness * roughness);
    double const       tangent = std::sqrt(1 - mu * mu);
    double const       step = std::acos(mu) / steps;
    double             area = 0;
    for (unsigned i = 0; i < steps; ++i) {
        double const angle = (i + .5) * step;
        double const s = std::cos(angle), c = std::sin(angle);
        double const a = tangent * s, b = mu * c;
        if (a > b) {
            double const arc = std::acos(b / a);
            area += (a * std::sin(arc) - b * arc) * std::pow(s, n + 1);
        }
    }
    return area * step * (n + 2) / (std::numbers::pi * mu);
}
} // namespace tajs::test
