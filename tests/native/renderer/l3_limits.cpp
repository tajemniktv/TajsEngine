#include "tests/support/l3_probe.h"

#include <cmath>
#include <iostream>
#include <numbers>

namespace {
TEST(RendererL3LimitsGpu, SharpReflectionMappedNormalsAndPhase) {
    constexpr unsigned   count = 65536;
    constexpr double     pi = std::numbers::pi;
    constexpr std::array roughness{.045, .1, .25, .5};
    constexpr std::array cosines{1., .8, .6, .28};
    constexpr std::array anisotropy{-.9, -.5, 0., .9};
    auto                 samples = tajs::test::l3_probe("L3Limits", 8 * count);
    for (unsigned row = 0; row < 4; ++row) {
        SCOPED_TRACE(row);
        double a2 = std::pow(roughness[row], 4);
        double g = anisotropy[row];
        double base_pdf = 0, coat_pdf = 0, energy = 0, reference = 0, diffuse = 0, mass = 0, first = 0, second = 0;
        for (unsigned j = 0; j < count; ++j) {
            auto const& p = samples[row * count + j];
            for (float value : p)
                ASSERT_TRUE(std::isfinite(value) && value >= 0);
            // Change variables from outgoing cosine to projected half-vector
            // CDF. At normal view the projected GGX kernel reduces to G1 du.
            double du = 1. / (count * (1 + a2));
            double u = (j + .5) * du;
            double d = 1 - (1 - a2) * u;
            double z = 1 - 2 * a2 * u / d;
            reference += du * 2 * z / (z + std::hypot(z, std::sqrt(a2 * (1 - z * z))));
            double area = 4 * pi * a2 * du / (d * d);
            energy += p[0] * area;
            auto const& extra = samples[(row + 4) * count + j];
            ASSERT_GT(extra[0], 0);
            ASSERT_GT(extra[1], 0);
            base_pdf += extra[0] * area;
            coat_pdf += extra[1] * area;
            double tilt = double(j) / 32768 - 1;
            ASSERT_EQ(extra[2], tilt > 0 ? tilt : 1.);
            ASSERT_EQ(extra[3], 1.F);
            diffuse += p[1] * 2 * pi / count;
            ASSERT_EQ(p[2], 0.F);
            double mu = (j + .5) * 2 / count - 1;
            double weight = p[3] * 4 * pi / count;
            mass += weight;
            first += mu * weight;
            second += .5 * (3 * mu * mu - 1) * weight;
        }
        std::cout << "roughness=" << roughness[row] << " reflected=" << energy << " reference=" << reference << " mapped=" << diffuse
                  << " phase mass=" << mass << '\n';
        // Below-horizon proposals account for the remaining mass.
        EXPECT_NEAR(base_pdf, 1 / (1 + a2), .0001);
        EXPECT_NEAR(coat_pdf, 1 / (1 + a2), .0001);
        EXPECT_NEAR(energy, reference, .001);
        EXPECT_LE(energy, 1.001);
        // Projecting the clipped cosine hemisphere onto the shading disk
        // leaves a half disk and a half ellipse of minor radius cos(tilt).
        EXPECT_NEAR(diffuse, (1 + cosines[row]) * .5, 3e-5);
        // Legendre moments of the HG distribution are powers of g.
        EXPECT_NEAR(mass, 1., 5e-6);
        EXPECT_NEAR(first, g, 5e-6);
        EXPECT_NEAR(second, g * g, 5e-6);
    }
}
} // namespace
