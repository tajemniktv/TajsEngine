#include "tests/support/l3_probe.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace {
TEST(RendererL4IncidentGpu, Radiometry) {
    // Perpendicular illuminance before receiver cosine, visibility and BSDF.
    constexpr std::array distances{0., .125, .5, 1., 2., 4., 7.999, 8., 8.001, 32.};
    constexpr std::array intensity{2., 3., 7.};
    auto const           rows = tajs::test::l3_probe("L4Incident", 2 * 6 * 10 * 17);
    unsigned             index = 0;
    for (unsigned mode = 0; mode < 6; ++mode) {
        SCOPED_TRACE(mode);
        for (double d : distances) {
            SCOPED_TRACE(d);
            for (int i = -8; i <= 8; ++i) {
                SCOPED_TRACE(i);
                auto const&  rgb = rows.at(index++);
                auto const&  ray = rows.at(index++);
                double const c = i / 8.;
                bool const   sun = mode == 0;
                bool const   reachable = sun || (d > 0 && (mode == 4 || d < 8));
                double       weight = 1.;
                if (mode == 2) {
                    // Cubic Hermite interpolation with zero endpoint slopes.
                    double const t = std::clamp(2 * c - .5, 0., 1.);
                    weight = 3 * t * t - 2 * t * t * t;
                } else if (mode == 5) {
                    double const angle = std::asin(std::abs(c) / 32);
                    weight = std::max(0., std::cos(angle) * (1 - 36 * std::tan(angle)));
                } else if (mode >= 3) {
                    // Lambertian element with spread coefficient 3/4.
                    weight = std::max(0., c - .75 * std::sin(std::acos(c)));
                }
                bool const active = reachable && weight > 0;
                EXPECT_EQ(rgb[3], active ? 1.F : 0.F);
                for (unsigned k = 0; k < 3; ++k) {
                    double const expected = active ? intensity[k] * weight / (sun ? 1. : d * d) : 0.;
                    EXPECT_NEAR(rgb[k], expected, expected * 2e-6);
                }
                EXPECT_NEAR(ray[0], sun ? std::sqrt(1 - c * c) : 0., 2e-6);
                EXPECT_EQ(ray[1], 0.F);
                EXPECT_NEAR(ray[2], sun ? c : reachable ? -1. : 0., 2e-6);
                EXPECT_EQ(ray[3], sun ? std::numeric_limits<float>::max() : reachable ? float(d) : 0.F);
            }
        }
    }
}
} // namespace
