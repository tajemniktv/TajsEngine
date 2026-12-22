#include "tests/support/l3_probe.h"
#include "tests/support/environment.h"

#include <array>
#include <cmath>
#include <numbers>

namespace {
struct Interface {
    double incident, transmitted;
    bool   sheet = false;
};

TEST(RendererL3GlassGpu, LosslessBoundaries) {
    constexpr std::array media{Interface{1, 1.5},    Interface{1.5, 1},    Interface{1, 1},
                               Interface{1.25, 1.5}, Interface{1.5, 1.25}, Interface{1, 1.5, true}};
    auto const           samples = tajs::test::l3_probe("L3Glass", 782);
    ASSERT_EQ(samples.size(), 782U);
    // At IOR 1.5 the tinted normal reflectance is (1, 0, .04). A saturated
    // channel must not remove the transmission proposal for the other two.
    for (unsigned scenario = 0; scenario < 4; ++scenario) {
        SCOPED_TRACE(scenario);
        bool const            sheet = scenario >= 2;
        double const          eta2 = sheet ? 1. : 2.25;
        std::array const      reflected{1., 0., sheet ? 1. / 13 : .04};
        std::array<double, 3> front{}, back{};
        for (unsigned i = 0; i < 48; ++i) {
            auto const& event = samples[588 + scenario * 48 + i];
            ASSERT_NEAR(std::abs(event[3]), 1., 1e-6);
            for (unsigned c = 0; c < 3; ++c)
                (event[3] > 0 ? front : back)[c] += event[c] / 48.;
        }
        for (unsigned c = 0; c < 3; ++c) {
            EXPECT_NEAR(front[c], reflected[c], 1e-5);
            EXPECT_NEAR(back[c] * eta2, 1 - reflected[c], 1e-5);
        }
        if (scenario % 2) {
            auto const& through = samples[780 + scenario / 2];
            ASSERT_GT(through[3], 0);
            double const scale = sheet ? 2. : 1. / 3;
            for (unsigned c = 0; c < 3; ++c)
                EXPECT_NEAR(through[c] * eta2 * scale * scale * std::numbers::pi / 16, 1 - reflected[c], 1e-5);
        }
    }
    for (unsigned i = 0; i < 192; ++i) {
        SCOPED_TRACE(i);
        auto const [n1, n2, sheet] = media.at(i / 32);
        double const c = double(i % 16 + 1) / 16;
        double const s = std::sqrt(1 - c * c);
        double const st = n1 * s / n2;
        bool const   tir = st >= 1;
        double const ct = tir ? 0 : std::sqrt(1 - st * st);
        // Compute transmitted power from the TE and TM electric-field
        // transmission amplitudes and the normal flux ratio.
        double const te = 2 * n1 * c / (n1 * c + n2 * ct);
        double const tm = 2 * n1 * c / (n2 * c + n1 * ct);
        double const single = 1 - .5 * (te * te + tm * tm) * n2 * ct / (n1 * c);
        // Sum the exiting powers for repeated internal sheet reflections.
        double reflected = single;
        if (sheet) {
            double flux = (1 - single) * single * (1 - single);
            for (unsigned bounce = 0; bounce < 128; ++bounce) {
                reflected += flux;
                flux *= single * single;
            }
        }
        auto const& f = samples[i];
        for (unsigned k = 0; k < 3; ++k)
            EXPECT_NEAR(f[k], reflected, 3e-6);
        bool const transmit = n1 == n2 || ((i & 16U) && !tir);
        EXPECT_EQ(f[3], float(transmit));
        auto const& d = samples[192 + i];
        EXPECT_NEAR(d[0], transmit && !sheet ? -st : -s, 2e-6);
        EXPECT_NEAR(d[1], 0, 1e-6);
        EXPECT_NEAR(d[2], transmit ? (sheet ? -c : -ct) : c, 3e-6);
        EXPECT_EQ(d[3], 1.F);

        if (transmit && !sheet && n1 != n2) {
            // Micro-normal is the macro normal. Its visible density is D*G1.
            // Snell angular magnification maps this to solid angle on each side.
            auto             lambda = [](double cosine) { return .5 * (std::sqrt(1. + (1. / (cosine * cosine) - 1.) / 16.) - 1.); };
            double const     eta = n2 / n1;
            double const     common = (1 - single) * 16 / std::numbers::pi / std::pow(c - eta * ct, 2);
            double const     coupling = common / (1 + lambda(c) + lambda(ct));
            auto const&      pair = samples[396 + i];
            std::array const expected{coupling * ct, common * eta * eta * ct / (1 + lambda(c)), coupling * eta * eta * c,
                                      common * c / (1 + lambda(ct))};
            auto             tolerance = [&](unsigned k) { return 1e-6 + 3e-5 * expected[k]; };
            for (unsigned k = 0; k < 4; ++k)
                EXPECT_NEAR(pair[k], expected[k], tolerance(k));
            // The two projected evaluations have separate error budgets.
            // Apply the radiance and cosine conversions to both bounds.
            EXPECT_NEAR(pair[0] * eta * eta / ct, pair[2] / c, tolerance(0) * eta * eta / ct + tolerance(2) / c);
        }
        if (c != 1)
            continue;
        // For roughness .5, alpha=.25, D(1)=16/pi. The micro-normal
        // to direction map scales each angular axis by 2 for reflection
        // or |1-n1/n2| for refraction. Radiance carries another (n1/n2)^2.
        bool const   crossing = (i & 16U) != 0;
        double const scale = crossing && !sheet ? 1 - n1 / n2 : 2;
        double const density = n1 == n2 ? 0 : (crossing ? 1 - reflected : reflected) * 16 / (std::numbers::pi * scale * scale);
        double const value = crossing && !sheet ? density * n1 * n1 / (n2 * n2) : density;
        auto const&  lobe = samples[384 + i / 16];
        EXPECT_NEAR(lobe[3], density, 1e-6 + 3e-6 * density);
        for (unsigned k = 0; k < 3; ++k)
            EXPECT_NEAR(lobe[k], value, 1e-6 + 3e-6 * value);
    }
}
} // namespace
