#include "tests/support/charlie.h"
#include "tests/support/l3_probe.h"

#include <cmath>
#include <iostream>
#include <numbers>
#include <span>

namespace {
constexpr double pi = std::numbers::pi;
// Include off-grid angles to exercise directional albedo interpolation.
constexpr std::array cosines{.28 * .28, .46 * .46, .73 * .73, 1.};
constexpr unsigned   side = 256, cells = side * side;

using tajs::test::charlie_lambda;
double fresnel(double c) { return .04 + .96 * std::pow(1 - c, 5); }

std::array<double, 2> layer_brdfs(double v, double l, double azimuth, double lambda) {
    double           vl = v * l + std::sqrt((1 - v * v) * (1 - l * l)) * std::cos(azimuth);
    double           vh = std::sqrt((1 + vl) / 2);
    double           nh = (v + l) / (2 * vh);
    double           sin2 = std::max(0., 1 - nh * nh);
    constexpr double alpha2 = 1. / 16;
    double           ggx = alpha2 / (pi * std::pow(sin2 + alpha2 * nh * nh, 2));
    auto             smith = [](double c) { return std::sqrt(1 + (1 / (c * c) - 1) / 16); };
    double           coat = fresnel(vh) * ggx / (2 * v * l * (smith(v) + smith(l)));
    double           sheen = 3 * std::sqrt(sin2) / (8 * pi * v * l * (1 + lambda));
    return {coat, sheen};
}

// Independently integrate the sheen albedo needed by the base attenuation.
// This is a hemispherical integral, separate from the fitted GPU table.
double sheen_albedo(double v, std::array<double, side> const& lambda) {
    double     sum = 0;
    auto const lv = charlie_lambda(v);
    for (unsigned j = 0; j < side; ++j) {
        double const l = (j + .5) / side;
        for (unsigned k = 0; k < side; ++k) {
            double const vl = v * l + std::sqrt((1 - v * v) * (1 - l * l)) * std::cos((k + .5) * 2 * pi / side);
            sum += .75 * std::sqrt(std::max(0., 1 - (v + l) * (v + l) / (2 * (1 + vl)))) / (v * (1 + lv + lambda[j]));
        }
    }
    return sum / cells;
}

void check_layer_sampling(std::span<std::array<float, 4> const> samples) {
    std::array<double, side> lambda{};
    for (unsigned j = 0; j < side; ++j) {
        lambda[j] = charlie_lambda((j + .5) / side);
    }
    double const normal_albedo = tajs::test::charlie_normal_albedo(1024);
    auto const   projected = [&](double l) {
        auto const   lobes = layer_brdfs(1, l, 0, charlie_lambda(l));
        double const crossing = .98 * (1 - .5 * fresnel(l));
        double const attenuation = 1 - .1 * std::max(normal_albedo, sheen_albedo(l, lambda));
        return l * (.5 * lobes[0] + crossing * (.1 * lobes[1] + .02 * attenuation / pi));
    };
    double reference = 0;
    for (unsigned j = 0; j < side; ++j) {
        reference += projected((j + .5) / side) * 2 * pi / side;
    }
    // Diffuse, GGX and Charlie proposals respectively. The two reflected
    // half-vector distributions lose samples below the geometric horizon.
    std::array const mass{1., 16. / 17., std::pow(.5, 1.5)};
    double           estimate = 0;
    unsigned         accepted = 0;
    for (unsigned row = 0; row < 3; ++row) {
        unsigned                 count = 0;
        std::array<double, side> cosine{}, energy{};
        for (unsigned k = 0; k < side; ++k) {
            double const u = (k + .5) / side;
            double const slope2 = u / (16 * (1 - u));
            cosine[k] = row == 0 ? std::sqrt(1 - u) : row == 1 ? (1 - slope2) / (1 + slope2) : 1 - 2 * std::pow(u, 2. / 3);
            if (cosine[k] > 0) {
                energy[k] = projected(cosine[k]);
            }
        }
        for (unsigned j = 0; j < cells; ++j) {
            auto const&    value = samples[row * cells + j];
            unsigned const k = row == 2 ? j % side : j / side;
            ASSERT_EQ(value[3] > 0, cosine[k] > 0);
            if (value[3] == 0) {
                continue;
            }
            ++count;
            double const l = value[1];
            ASSERT_NEAR(l, cosine[k], 2e-6);
            ASSERT_GT(l, 0.);
            ASSERT_LE(l, 1.);
            double const nh2 = (1 + l) * .5;
            double const coat = .0625 / (4 * pi * std::pow(1 - .9375 * nh2, 2));
            double const sheen = 3 * std::sqrt(1 - nh2) / (8 * pi);
            double const density = (l / pi + coat + sheen) / 3;
            ASSERT_NEAR(value[3], density, 1e-5 + .001 * density);
            ASSERT_GE(value[2], 0);
            // The Charlie law and its directional albedo are fitted on
            // GPU. Retain the independent one-percent layer error budget.
            ASSERT_NEAR(value[2], energy[k] / density, .001 + .01 * energy[k] / density);
            estimate += value[2] / (3. * cells);
        }
        EXPECT_NEAR(double(count) / cells, mass[row], .005);
        accepted += count;
    }
    double const limit = .001 + .01 * reference;
    EXPECT_NEAR(estimate, reference, limit);
    EXPECT_GT(estimate * (3. * cells / accepted) - reference, limit);
    std::cout << "Coat sheen base accepted=" << accepted << " trials=" << 3 * cells << " integral=" << reference << " sampled=" << estimate
              << '\n';
}

TEST(RendererL3LayersGpu, AngularResponseAndEnergy) {
    auto samples = tajs::test::l3_probe("L3Layers", 64 + 63 * cells);
    check_layer_sampling(std::span(samples).last(3 * cells));
    constexpr std::array views{.0001, .001, .005, .01, .05, .125, .5};
    constexpr std::array roughness{.07, .1, .15, .2, .3, .75, 1.};
    for (unsigned row = 0; row < views.size() * roughness.size(); ++row) {
        double const v = views[row % views.size()], r = roughness[row / views.size()];
        SCOPED_TRACE(v);
        SCOPED_TRACE(r);
        unsigned const offset = 64 + (row + 4) * cells;
        double const   n = 1 / (r * r), lambda = charlie_lambda(v, r);
        double         bare = 0, base = 0, reference = 0;
        for (unsigned j = 0; j < side; ++j) {
            // Concentrate angular samples near the horizon. For l = u^2,
            // the solid-angle measure includes dl = 2u du.
            double const u = (j + .5) / side;
            double const l = u * u;
            double const masking = 1 / (1 + lambda + charlie_lambda(l, r));
            for (unsigned k = 0; k < side; ++k) {
                double const phi = (k + .5) * 2 * pi / side;
                double const vl = v * l + std::sqrt((1 - v * v) * (1 - l * l)) * std::cos(phi);
                double const sin2 = std::max(0., 1 - (v + l) * (v + l) / (2 * (1 + vl)));
                reference += 2 * u * (n + 2) * std::pow(sin2, n / 2) * masking / (4 * v * cells);
                auto const& sample = samples[offset + k * side + j];
                ASSERT_GE(sample[0], 0);
                ASSERT_GE(sample[1], 0);
                ASSERT_NEAR(sample[0], sample[2], 1e-6 + 1e-5 * sample[0]);
                bare += 2 * u * sample[0] * 2 * pi / cells;
                base += 2 * u * sample[1] * 2 * pi / cells;
            }
        }
        std::cout << "sheen r=" << r << " nv=" << v << " measured=" << bare << " reference=" << reference << " layered=" << bare + base
                  << " table=" << samples[offset][3] << '\n';
        EXPECT_LE(bare + base, 1.0001);
        EXPECT_NEAR(bare, reference, .0001 + .009 * reference);
        EXPECT_NEAR(samples[offset][3], reference, .01);
        // Independent incident-direction integral above vs the actual path
        // proposal. Include rejected half-vectors in the trial count.
        if (v == .125) {
            unsigned const start = 64 + (53 + row / views.size()) * cells;
            double         sampled = 0;
            for (unsigned j = 0; j < cells; ++j) {
                auto const& value = samples[start + j];
                if (value[3] == 0) {
                    continue;
                }
                ASSERT_GT(value[1], 0);
                ASSERT_GE(value[2], 0);
                double const vh = std::sqrt((1 + std::sqrt(1 - v * v) * value[0] + v * value[1]) / 2);
                double const nh = (v + value[1]) / (2 * vh);
                double const density = (n + 2) * std::pow(std::max(0., 1 - nh * nh), n / 2) * nh / (8 * pi * vh);
                ASSERT_NEAR(value[3], density, 2e-6 + .0005 * density);
                sampled += value[2] / cells;
            }
            EXPECT_NEAR(sampled, reference, .0005 + .009 * reference);
        }
    }
    std::array<double, 4> albedo{};
    for (unsigned i = 0; i < 4; ++i) {
        SCOPED_TRACE(i);
        std::array<double, 2>    reference{}, measured{};
        double                   combined = 0;
        std::array<double, side> lambda{};
        for (unsigned j = 0; j < side; ++j)
            lambda[j] = charlie_lambda(cosines[i]) + charlie_lambda((j + .5) / side);
        for (unsigned j = 0; j < cells; ++j) {
            double      l = (j % side + .5) / side;
            auto        brdf = layer_brdfs(cosines[i], l, (j / side + .5) * 2 * pi / side, lambda[j % side]);
            auto const& pixel = samples[64 + i * cells + j];
            for (float x : pixel)
                ASSERT_TRUE(std::isfinite(x) && x >= 0);
            for (unsigned k = 0; k < 2; ++k) {
                reference[k] += brdf[k] * l * 2 * pi / cells;
                measured[k] += pixel[k] * 2 * pi / cells;
            }
            combined += (pixel[2] + pixel[3]) * 2 * pi / cells;
        }
        for (unsigned k = 0; k < 2; ++k) {
            EXPECT_NEAR(measured[k], reference[k], k == 0 ? 1e-4 : .0001 + .009 * reference[k]);
            EXPECT_LE(measured[k], 1.0001);
        }
        EXPECT_LE(combined, 1.0001);
        albedo[i] = reference[1];
    }
    for (unsigned i = 0; i < 4; ++i)
        for (unsigned j = 0; j < 4; ++j)
            for (unsigned a = 0; a < 4; ++a) {
                unsigned index = 16 * i + 4 * j + a;
                SCOPED_TRACE(index);
                double     v = cosines[i], l = cosines[j];
                auto       brdf = layer_brdfs(v, l, a * pi / 4, charlie_lambda(v) + charlie_lambda(l));
                double     crossing = (1 - .5 * fresnel(v)) * (1 - .5 * fresnel(l));
                std::array expected{brdf[0], brdf[1], .5 * brdf[0] + .5 * crossing * brdf[1],
                                    crossing * (1 - .75 * std::max(albedo[i], albedo[j])) / pi};
                for (unsigned k = 0; k < 4; ++k) {
                    SCOPED_TRACE(k);
                    double       forward = samples[index][k] / l;
                    double       reverse = samples[16 * j + 4 * i + a][k] / v;
                    double const tolerance = k == 0   ? 2e-6 + 4e-5 * expected[k]
                                             : k == 3 ? .75 * crossing * .01 / pi
                                                      : 2e-6 + .009 * brdf[1];
                    EXPECT_NEAR(forward, expected[k], tolerance);
                    EXPECT_NEAR(forward, reverse, 4e-6 + 8e-5 * expected[k]);
                }
            }
}
} // namespace
