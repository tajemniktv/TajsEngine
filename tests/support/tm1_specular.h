#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <stdexcept>

namespace tajs::test::tm1 {
using Vec = std::array<double, 3>;

inline Vec unit(Vec v) {
    double const length = std::hypot(v[0], v[1], v[2]);
    if (!(length > 0) || !std::isfinite(length))
        throw std::invalid_argument("Expected a finite nonzero direction.");
    return {v[0] / length, v[1] / length, v[2] / length};
}

// Projected single-scattering GGX for unit incident light. All directions
// point away from the surface. The fixture has no geometric-normal clamp.
inline double specular(Vec normal, Vec view, Vec light, double roughness, double f0 = .04) {
    auto const   cosine = [](Vec a, Vec b) { return std::clamp(a[0] * b[0] + a[1] * b[1] + a[2] * b[2], -1., 1.); };
    auto const   n = unit(normal), v = unit(view), l = unit(light);
    double const nv = cosine(n, v), nl = cosine(n, l);
    if (nv <= 0 || nl <= 0)
        return 0;
    auto const   h = unit({v[0] + l[0], v[1] + l[1], v[2] + l[2]});
    double const nh = cosine(n, h);
    double const a2 = std::pow(std::clamp(roughness, .045, 1.), 4);
    double const d = a2 / (std::numbers::pi * std::pow((1 - nh * nh) + a2 * nh * nh, 2));
    auto const   projected = [a2](double c) { return std::sqrt(a2 + (1 - a2) * c * c); };
    double const visibility = .5 / (nl * projected(nv) + nv * projected(nl));
    double const fresnel = f0 + (1 - f0) * std::pow(1 - cosine(v, h), 5);
    return nl * d * visibility * fresnel;
}
} // namespace tajs::test::tm1
