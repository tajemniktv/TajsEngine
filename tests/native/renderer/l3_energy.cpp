#include "tests/support/l3_probe.h"

#include <cmath>
#include <numbers>
#include <iostream>

namespace {
TEST(RendererL3EnergyGpu, WhiteFurnace) {
    constexpr std::array views{1., .5, .125};
    constexpr std::array models{"Lambert", "unit GGX", "diffuse transmission", "dielectric", "coat", "sheen", "anisotropic metal", "retro"};
    constexpr unsigned   stride = 64 * 64 + 128 * 128;
    auto const           values = tajs::test::l3_probe("L3Energy", 24 * stride);
    for (unsigned row = 0; row < 24; ++row) {
        auto   kind = row / 3;
        double nv = views[row % 3];
        SCOPED_TRACE(models[kind]);
        SCOPED_TRACE(nv);
        std::array<double, 4> prior{};
        unsigned              start = row * stride;
        for (unsigned side : {64U, 128U}) {
            std::array<double, 4> sums{};
            for (unsigned i = 0; i < side * side; ++i) {
                auto const& power = values.at(start + i);
                for (unsigned j = 0; j < 4; ++j) {
                    ASSERT_TRUE(std::isfinite(power[j])) << i;
                    ASSERT_GE(power[j], 0.F) << i;
                    sums[j] += power[j];
                }
                ASSERT_NEAR(power[0], power[1], 1e-6) << i;
                ASSERT_NEAR(power[2], power[3], 1e-6) << i;
            }
            start += side * side;
            // Both entry points already include |N.L|. Integrate d(phi) d(cos theta).
            for (auto& sum : sums)
                sum *= 2 * std::numbers::pi / (side * side);
            if (side == 128) {
                std::cout << models[kind] << " nv=" << nv << " reflected=" << sums[0] << " transmitted=" << sums[2]
                          << " delta=" << (sums[0] + sums[2] - prior[0] - prior[2]) << '\n';
                EXPECT_GT(sums[0], 0.);

                for (unsigned j = 0; j < 4; ++j)
                    EXPECT_NEAR(sums[j], prior[j], .001);
                for (unsigned j : {0U, 1U}) {
                    EXPECT_LE(sums[j] + sums[j + 2], 1.001);
                    EXPECT_NEAR(sums[j + 2], kind == 2 ? .375 : 0., 1e-6);
                    if (kind == 0 || kind == 2)
                        EXPECT_NEAR(sums[j], kind == 0 ? 1. : .625, 1e-6);
                    // Unit Fresnel and alpha=1 reduce the azimuth-integrated
                    // projected GGX response to mu/(mu+nv) on [0,1].
                    if (kind == 1)
                        EXPECT_NEAR(sums[j], 1. - nv * std::log1p(1. / nv), 3e-5);
                }
            }
            prior = sums;
        }
    }
}
} // namespace
