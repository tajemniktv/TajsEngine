#include "tests/support/l3_probe.h"

#include <array>
#include <cmath>
#include <numbers>

namespace {
constexpr double pi = std::numbers::pi;
struct Moments {
    double mass{}, lateral{}, axial{};
    void add(double weight, double x, double z) {
        mass += weight;
        lateral += weight * x;
        axial += weight * z;
    }
};
using Distribution = std::array<Moments, 4>;

// Integrate over facet normals and push the power through each Snell event.
// No inverse half-vector calculation or outgoing solid-angle Jacobian is
// shared with the shader. Lost probability is retained as zero contribution.
Distribution facet_integral(double v, double eta, unsigned side) {
    constexpr double a2 = .75 * .75 * .75 * .75;
    auto             lambda = [](double z) { return .5 * (std::sqrt(1 + a2 * (1 / (z * z) - 1)) - 1); };
    double const     area = 2 * pi / (side * side);
    double const     vx = std::sqrt(1 - v * v);
    Distribution     out{};
    for (unsigned y = 0; y < side; ++y) {
        double const az = std::cos(2 * pi * (y + .5) / side);
        for (unsigned i = 0; i < side; ++i) {
            double const z = (i + .5) / side;
            double const x = az * std::sqrt(1 - z * z);
            double const c = v * z + vx * x;
            if (c <= 0)
                continue;
            double const slope2 = 1 / (z * z) - 1;
            double const D = a2 / (pi * std::pow(z * z * (a2 + slope2), 2));
            double const st2 = (1 - c * c) / (eta * eta);
            double const ct = st2 >= 1 ? 0 : std::sqrt(1 - st2);
            double const te = 2 * c / (c + eta * ct), tm = 2 * c / (eta * c + ct);
            double const transmission = .5 * (te * te + tm * tm) * eta * ct / c;
            auto         event = [&](unsigned k, double probability, double dx, double dz) {
                if (dz <= 0)
                    return;
                double const flux = area * D * c * probability / v;
                out[k].add(flux / (1 + lambda(v)), dx, dz);
                out[k + 1].add(flux / (1 + lambda(v) + lambda(dz)), dx, dz);
            };
            event(0, 1 - transmission, 2 * c * x - vx, 2 * c * z - v);
            if (ct > 0)
                event(2, transmission, (c / eta - ct) * x - vx / eta, v / eta + (ct - c / eta) * z);
        }
    }
    return out;
}

TEST(RendererL3RoughGpu, InterfacePowerAndAngularMoments) {
    constexpr unsigned side = 256, count = side * side;
    auto const         samples = tajs::test::l3_probe("L3Rough", 4 * count + 1);
    // Three-band dispersion 2 at IOR 1.5 gives a full blue-red span of .05.
    constexpr std::array bands{1.475, 1.5, 1.525, 1.5};
    for (unsigned k = 0; k < 4; ++k)
        EXPECT_NEAR(samples.back()[k], bands[k], 2e-7);
    for (unsigned scenario = 0; scenario < 4; ++scenario) {
        SCOPED_TRACE(scenario);
        double const v = scenario % 2 == 0 ? .8 : .5, eta = scenario >= 2 ? 2. / 3. : 1.5;
        Distribution actual{};
        for (unsigned i = 0; i < count; ++i) {
            auto const&  row = samples[scenario * count + i];
            double const z = (i % side + .5) / side;
            double const x = std::sqrt(1 - z * z) * std::cos(2 * pi * (i / side + .5) / side);
            for (unsigned k = 0; k < 4; ++k) {
                ASSERT_TRUE(std::isfinite(row[k])) << i;
                ASSERT_GE(row[k], 0.F) << i;
                // Convert transmitted radiance to power for the furnace.
                actual[k].add(row[k] * (k == 3 ? eta * eta : 1) * 2 * pi / count, x, z);
            }
        }
        auto const coarse = facet_integral(v, eta, 256);
        auto const fine = facet_integral(v, eta, 512);
        for (unsigned k = 0; k < 4; ++k) {
            SCOPED_TRACE(k);
            for (auto member : {&Moments::mass, &Moments::lateral, &Moments::axial}) {
                EXPECT_NEAR(coarse[k].*member, fine[k].*member, .0005);
                EXPECT_NEAR(actual[k].*member, fine[k].*member, .002);
            }
        }
        EXPECT_LE(actual[0].mass + actual[2].mass, 1.);
        EXPECT_LE(actual[1].mass + actual[3].mass, 1.);
    }
}
} // namespace
