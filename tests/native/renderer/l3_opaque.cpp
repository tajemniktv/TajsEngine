#include "tests/support/l3_probe.h"
#include "tests/support/environment.h"

#include <array>
#include <cmath>
#include <numbers>

namespace {
// The only shared inputs with the shader are the material examples and
// directions. Evaluate the reciprocal BRDF without projected solid angle.
struct Direction {
    double x, y, z;
};
constexpr std::array<Direction, 5> directions{{{0, 0, 1}, {.6, 0, .8}, {0, -.8, .6}, {-.96, 0, .28}, {0, 0, -1}}};
constexpr std::array<double, 3>    albedo{.125, .5, .875};
struct Example {
    double                ior, metal, alpha, strength;
    std::array<double, 3> tint;
    bool                  unlit = false;
};
constexpr std::array<Example, 8> examples{{{1, 0, .25, 1, {1, 1, 1}},
                                           {1.5, 0, .25, 1, {1, 1, 1}},
                                           {1.5, 1, .25, 1, {1, 1, 1}},
                                           {1.5, .375, 1, 1, {1, 1, 1}},
                                           {2, 0, .25, .75, {.25, 1, .5}},
                                           {1.5, 0, .25, 1, {1, 1, 1}, true},
                                           // Zero and the authored floor must agree even at the GGX peak.
                                           {1.5, 0, .045 * .045, 1, {1, 1, 1}},
                                           {1.5, 0, .045 * .045, 1, {1, 1, 1}}}};

std::array<double, 4> opaque(Example const& m, Direction v, Direction l, unsigned c) {
    using std::numbers::pi;
    if (m.unlit || v.z <= 0 || l.z <= 0)
        return {};
    // Half angle from the separation of the two unit directions.
    double vh = std::sqrt((1 + v.x * l.x + v.y * l.y + v.z * l.z) / 2);
    double nh = (v.z + l.z) / (2 * vh);
    auto   tan2 = [](double cosine) { return 1 / (cosine * cosine) - 1; };
    auto   lambda = [&](double cosine) { return (std::sqrt(1 + m.alpha * m.alpha * tan2(cosine)) - 1) / 2; };
    // GGX in slope space and height-correlated Smith masking.
    double d = 1 / (pi * std::pow(m.alpha * nh * nh * (1 + tan2(nh) / (m.alpha * m.alpha)), 2));
    double g = 1 / (1 + lambda(v.z) + lambda(l.z));
    double response = d * g / (4 * v.z * l.z);
    double f0 = std::pow((m.ior - 1) / (m.ior + 1), 2);
    auto   schlick = [](double cosine, double base) { return base + (1 - base) * std::pow(1 - cosine, 5); };
    auto   dielectric = [&](double cosine, double tint) { return m.ior == 1 ? 0. : m.strength * schlick(cosine, f0 * tint); };
    // Every fixture has maximum tint one. The engine model applies the
    // brightest interface channel to each diffuse crossing.
    double through = (1 - dielectric(v.z, 1)) * (1 - dielectric(l.z, 1));
    return {albedo[c] * (1 - m.metal) * through / pi, (1 - m.metal) * dielectric(vh, m.tint[c]) * response,
            m.metal * schlick(vh, albedo[c]) * response, 0};
}

TEST(RendererL3OpaqueGpu, ProjectedLobesAndReciprocity) {
    constexpr unsigned n = directions.size();
    constexpr unsigned count = examples.size() * n * n * 4;
    auto const         samples = tajs::test::l3_probe("L3Opaque", count);
    ASSERT_EQ(samples.size(), count);
    for (unsigned m = 0; m < examples.size(); ++m)
        for (unsigned v = 0; v < n; ++v)
            for (unsigned l = 0; l < n; ++l)
                for (unsigned c = 0; c < 3; ++c) {
                    auto reference = opaque(examples[m], directions[v], directions[l], c);
                    for (unsigned k = 0; k < 4; ++k) {
                        unsigned index = ((m * n + v) * n + l) * 4 + k;
                        SCOPED_TRACE(index);
                        SCOPED_TRACE(c);
                        auto const& sample = samples[index];
                        ASSERT_EQ(sample[3], 1.F);
                        double expected = reference[k] * directions[l].z;
                        double actual = sample[c];
                        EXPECT_GE(actual, 0);
                        EXPECT_NEAR(actual, expected, expected == 0 ? 0 : 1e-7 + 2e-5 * expected);
                        if (directions[l].z > 0 && directions[v].z > 0) {
                            double reverse = samples[((m * n + l) * n + v) * 4 + k][c];
                            EXPECT_NEAR(actual / directions[l].z, reverse / directions[v].z, 2e-7 + 2e-5 * reference[k]);
                        }
                    }
                }
}
} // namespace
