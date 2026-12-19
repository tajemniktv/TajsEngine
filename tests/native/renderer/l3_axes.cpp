#include "tests/support/l3_probe.h"

#include <array>
#include <cmath>
#include <numbers>

namespace {
struct Direction {
    double x, y, z;
};
constexpr std::array<Direction, 9> directions{
    {{0, 0, 1}, {.8, 0, .6}, {-.8, 0, .6}, {0, .8, .6}, {0, -.8, .6}, {.48, .64, .6}, {-.48, -.64, .6}, {.96, 0, .28}, {-.96, 0, .28}}};

// Work in world-space slope coordinates. The inverse quadratic form maps
// a slope to the unit GGX distribution. The dual form gives Smith masking.
struct SlopeEllipse {
    double                  tx, ty, major;
    static constexpr double minor = .25;
    double squared(double x, double y, bool inverse) const {
        double t = x * tx + y * ty;
        double b = y * tx - x * ty;
        return inverse ? t * t / (major * major) + b * b / (minor * minor) : t * t * major * major + b * b * minor * minor;
    }
    double lambda(Direction w) const { return .5 * (std::sqrt(1 + squared(w.x, w.y, false) / (w.z * w.z)) - 1); }
};
constexpr std::array<SlopeEllipse, 4> axes{{{1, 0, .25}, {1, 0, 43. / 64}, {0, 1, 43. / 64}, {.6, .8, 43. / 64}}};

std::array<double, 4> reference(SlopeEllipse axis, Direction v, Direction l, double sign) {
    // A retro event reverses the tangential components of the incident
    // direction. Infer microfacet slopes directly from the direction pair.
    double                sx = (sign * v.x + l.x) / (v.z + l.z), sy = (sign * v.y + l.y) / (v.z + l.z);
    double                slope = 1 + axis.squared(sx, sy, true);
    double                projected = 1 + sx * sx + sy * sy;
    double                D = projected * projected / (std::numbers::pi * axis.major * axis.minor * slope * slope);
    double                cosine = std::sqrt(.5 * (1 + sign * (v.x * l.x + v.y * l.y) + v.z * l.z));
    double                G = 1 / (1 + axis.lambda(v) + axis.lambda(l));
    std::array<double, 4> result{.125, .5, .875, 0};
    for (unsigned k = 0; k < 3; ++k) {
        double F = result[k] + (1 - result[k]) * std::pow(1 - cosine, 5);
        result[k] = F * D * G / (4 * v.z);
    }
    // The reflection Jacobian cancels the visible normal projection.
    result[3] = D / (4 * v.z * (1 + axis.lambda(v)));
    return result;
}

TEST(RendererL3AxesGpu, AngularResponseDensityAndReciprocity) {
    constexpr std::array mix{0., .375, 1.};
    constexpr unsigned   n = directions.size();
    auto                 samples = tajs::test::l3_probe("L3Axes", mix.size() * axes.size() * n * n);
    unsigned             base = 0;
    for (double weight : mix)
        for (auto axis : axes) {
            for (unsigned i = 0; i < n; ++i)
                for (unsigned j = 0; j < n; ++j) {
                    unsigned index = base + i * n + j;
                    SCOPED_TRACE(index);
                    auto        v = directions[i], l = directions[j];
                    auto        ordinary = reference(axis, v, l, 1);
                    auto        retro = reference(axis, v, l, -1);
                    auto const& forward = samples.at(index);
                    auto const& reverse = samples.at(base + j * n + i);
                    for (unsigned c = 0; c < 4; ++c) {
                        SCOPED_TRACE(c);
                        double expected = (1 - weight) * ordinary[c] + weight * retro[c];
                        ASSERT_GT(forward[c], 0.F);
                        ASSERT_NEAR(forward[c], expected, 1e-7 + 2e-5 * expected);
                        // PDFs are conditional on the view. Only compare BRDF values.
                        if (c < 3)
                            ASSERT_NEAR(forward[c] / l.z, reverse[c] / v.z, 2e-7 + 2e-5 * expected / l.z);
                    }
                }
            base += n * n;
        }
}
} // namespace
