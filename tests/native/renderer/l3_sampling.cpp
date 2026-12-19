#include "tests/support/l3_probe.h"
#include "tests/support/environment.h"

#include <cmath>
#include <numbers>

namespace {
TEST(RendererL3SamplingGpu, GgxAndEqualMixture) {
    constexpr double   pi = std::numbers::pi;
    constexpr unsigned samples = 4096;
    auto               results = tajs::test::l3_probe("L3Sampling", 2 * 6 * samples);
    ASSERT_EQ(results.size(), 2 * 6 * samples);
    for (unsigned scenario = 0; scenario < 4; ++scenario) {
        SCOPED_TRACE(scenario);
        // Normal incidence. With no dielectric specular, grey base 1/4 and
        // 50% metal, the two proposals have identical weight 1/8.
        double const metal = scenario >= 2 ? .5 : 1.;
        double const a2 = scenario % 2 ? 1. : 1. / 16.;
        unsigned     accepted = 0;
        double       x = 0, y = 0;
        for (unsigned j = 0; j < samples; ++j) {
            SCOPED_TRACE(j);
            auto const& d = results[2 * (scenario * samples + j)];
            auto const& w = results[2 * (scenario * samples + j) + 1];
            // Invert the projected GGX slope CDF, then double the half angle.
            // Rejections below the horizon carry probability mass, not weight.
            double const u = (double(j % 256) + .5) / 256.;
            double const slope2 = a2 * u / (1 - u);
            bool const   diffuse = metal == .5 && j < samples / 2;
            double const z = diffuse ? std::sqrt(1 - u) : (1 - slope2) / (1 + slope2);
            ASSERT_EQ(d[3], z > 0 ? 1.F : 0.F);
            if (z <= 0)
                continue;
            ++accepted;
            x += d[0];
            y += d[1];
            ASSERT_NEAR(d[2], z, 2e-6);
            ASSERT_NEAR(std::hypot(d[0], d[1], d[2]), 1., 2e-6);
            // At normal incidence the reflection Jacobian cancels N.H,
            // giving D/4 per steradian even for clipped GGX proposals.
            double const h2 = (1 + z) / 2;
            double const D = a2 / (pi * std::pow(1 + (a2 - 1) * h2, 2));
            double const pdf = metal * D / 4 + (1 - metal) * z / pi;
            ASSERT_NEAR(w[3], pdf, 1e-5);
            double const G = 2 * z / (z + std::sqrt(a2 + (1 - a2) * z * z));
            double const F = .25 + .75 * std::pow(1 - std::sqrt(h2), 5);
            double const energy = (1 - metal) * .25 * z / pi + metal * D * G * F / 4;
            for (unsigned c = 0; c < 3; ++c)
                ASSERT_NEAR(w[c], energy / pdf, 1e-5);
        }
        EXPECT_NEAR(double(accepted) / samples, 1 - metal + metal / (1 + a2), .5 / 256);
        EXPECT_NEAR(x / accepted, 0., 1e-6);
        EXPECT_NEAR(y / accepted, 0., 1e-6);
    }
    // At alpha=1 the reflected direction is uniform on a spherical cap.
    // Its upper hemisphere has mass 1/(1+nv). Count rejected trials in
    // the denominator when estimating white-furnace reflectance.
    for (unsigned scenario : {4U, 5U}) {
        double   nv = scenario == 4 ? .5 : .125;
        double   energy = 0;
        unsigned accepted = 0;
        for (unsigned j = 0; j < samples; ++j) {
            unsigned    index = 2 * (scenario * samples + j);
            auto const& d = results[index];
            auto const& w = results[index + 1];
            if (d[3] == 0)
                continue;
            ++accepted;
            ASSERT_EQ(d[3], 1.F);
            ASSERT_GT(d[2], 0.F);
            ASSERT_NEAR(std::hypot(d[0], d[1], d[2]), 1., 2e-6);
            ASSERT_NEAR(w[3], 1 / (2 * pi * (1 + nv)), 1e-6);
            for (unsigned c = 0; c < 3; ++c)
                ASSERT_NEAR(w[c], d[2] * (1 + nv) / (d[2] + nv), 2e-6);
            energy += w[0];
        }
        EXPECT_NEAR(double(accepted) / samples, 1 / (1 + nv), .5 / 256);
        EXPECT_NEAR(energy / samples, 1 - nv * std::log1p(1 / nv), .0001);
    }
}
} // namespace
