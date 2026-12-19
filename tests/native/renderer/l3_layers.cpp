#include "tests/support/l3_probe.h"

#include <cmath>
#include <numbers>

namespace {
constexpr double pi = std::numbers::pi;
// Choose exact nodes of the sqrt-cosine lookup. Derive the stored albedos
// by integrating the lobe independently, without reading any table entries.
constexpr std::array cosines{.28 * .28, .46 * .46, .73 * .73, 1.};
constexpr unsigned   side = 256, cells = side * side;

double charlie_lambda(double mu) {
    // Conty-Kulla fit specialized at unit perceptual roughness.
    auto fit = [](double u) { return 21.5473 / (1 + 3.82987 * std::pow(u, .19823)) - 1.97760 * u - 4.32054; };
    return std::exp(mu <= .5 ? fit(mu) : 2 * fit(.5) - fit(1 - mu));
}
double fresnel(double c) { return .04 + .96 * std::pow(1 - c, 5); }

std::array<double, 2> layer_brdfs(double v, double l, double azimuth) {
    double           vl = v * l + std::sqrt((1 - v * v) * (1 - l * l)) * std::cos(azimuth);
    double           vh = std::sqrt((1 + vl) / 2);
    double           nh = (v + l) / (2 * vh);
    double           sin2 = std::max(0., 1 - nh * nh);
    constexpr double alpha2 = 1. / 16;
    double           ggx = alpha2 / (pi * std::pow(sin2 + alpha2 * nh * nh, 2));
    auto             smith = [](double c) { return std::sqrt(1 + (1 / (c * c) - 1) / 16); };
    double           coat = fresnel(vh) * ggx / (2 * v * l * (smith(v) + smith(l)));
    double           sheen = 3 * std::sqrt(sin2) / (8 * pi * v * l * (1 + charlie_lambda(v) + charlie_lambda(l)));
    return {coat, sheen};
}

TEST(RendererL3LayersGpu, AngularResponseAndEnergy) {
    auto                  samples = tajs::test::l3_probe("L3Layers", 64 + 4 * cells);
    std::array<double, 4> albedo{};
    for (unsigned i = 0; i < 4; ++i) {
        SCOPED_TRACE(i);
        std::array<double, 2> reference{}, measured{};
        double                combined = 0;
        for (unsigned j = 0; j < cells; ++j) {
            double      l = (j % side + .5) / side;
            auto        brdf = layer_brdfs(cosines[i], l, (j / side + .5) * 2 * pi / side);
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
            EXPECT_NEAR(measured[k], reference[k], 1e-4);
            EXPECT_LE(measured[k], 1.0001);
        }
        EXPECT_LE(combined, 1.0001);
        albedo[i] = std::round(reference[1] * 255) / 255;
    }
    for (unsigned i = 0; i < 4; ++i)
        for (unsigned j = 0; j < 4; ++j)
            for (unsigned a = 0; a < 4; ++a) {
                unsigned index = 16 * i + 4 * j + a;
                SCOPED_TRACE(index);
                double     v = cosines[i], l = cosines[j];
                auto       brdf = layer_brdfs(v, l, a * pi / 4);
                double     crossing = (1 - .5 * fresnel(v)) * (1 - .5 * fresnel(l));
                std::array expected{brdf[0], brdf[1], .5 * brdf[0] + .5 * crossing * brdf[1],
                                    crossing * (1 - .75 * std::max(albedo[i], albedo[j])) / pi};
                for (unsigned k = 0; k < 4; ++k) {
                    SCOPED_TRACE(k);
                    double forward = samples[index][k] / l;
                    double reverse = samples[16 * j + 4 * i + a][k] / v;
                    EXPECT_NEAR(forward, expected[k], 2e-6 + 4e-5 * expected[k]);
                    EXPECT_NEAR(forward, reverse, 4e-6 + 8e-5 * expected[k]);
                }
            }
}
} // namespace
