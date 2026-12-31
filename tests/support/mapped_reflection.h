#pragma once

#include <algorithm>
#include <cmath>
#include <numbers>

namespace tajs::test::reflection {
struct Direction {
    double x, y, z;
};

// Unit Fresnel GGX with height-correlated Smith masking. The visible
// normal density loses V.H under the reflection Jacobian, leaving
// D G1(V) / (4 N.V) per steradian for an accepted proposal.
struct GgxControl {
    double brdf, density;
};

inline GgxControl ggx_control(double alpha, double nv, double nl, double vh) {
    using std::numbers::pi;
    double nh = (nv + nl) / (2 * vh);
    auto   tan2 = [](double cosine) { return 1 / (cosine * cosine) - 1; };
    auto   lambda = [&](double cosine) { return (std::sqrt(1 + alpha * alpha * tan2(cosine)) - 1) / 2; };
    double d = 1 / (pi * std::pow(alpha * nh * nh * (1 + tan2(nh) / (alpha * alpha)), 2));
    double g = 1 / (1 + lambda(nv) + lambda(nl));
    return {d * g / (4 * nv * nl), d / (4 * nv * (1 + lambda(nv)))};
}

// At least one of the directions lies in the XZ plane.
inline double cosine(Direction a, Direction b) { return a.x * b.x + a.z * b.z; }

inline Direction horizon_frame(Direction mapped, Direction observer, unsigned mode) {
    if (mode == 0 || (mapped.z > 0 && (mode == 3 || cosine(mapped, observer) > 0))) {
        return mapped;
    }
    if (mode == 1 || mode == 3) {
        return {0, 0, 1};
    }
    // Positive X chart. The nearest admissible elevation above the
    // tangent is the larger of zero and the view's horizon angle.
    double const angle = std::max(0., std::atan2(-observer.x, observer.z));
    double const x = std::cos(angle), z = std::sin(angle) + 1. / 255;
    double const length = std::hypot(x, z);
    return {x / length, 0, z / length};
}

inline Direction unit_xz(double x, double z) {
    double const length = std::hypot(x, z);
    return {x / length, 0, z / length};
}
} // namespace tajs::test::reflection
