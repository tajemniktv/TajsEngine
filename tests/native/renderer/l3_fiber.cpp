#include "tests/support/l3_probe.h"

#include <array>
#include <cmath>
#include <numbers>

namespace {
constexpr double pi = std::numbers::pi;
using Spectrum = std::array<double, 3>;
struct Strand {
    std::array<Spectrum, 4> power{};
    std::array<double, 4>   center{}, tilt{};
    Spectrum                total{};
};

// Trace a unit-radius chord. Sum the escaping powers order by order
// rather than using a closed-form tail for higher internal reflections.
Strand strand(Spectrum view, bool absorbing) {
    constexpr double eta = 1.55;
    auto [x, y, z] = view;
    double cos_t = std::sqrt(1 - (x * x + y * y) / (eta * eta));
    double flux = 2 * eta * z * cos_t * (1 / std::pow(z + eta * cos_t, 2) + 1 / std::pow(eta * z + cos_t, 2));
    double chord = 2 * cos_t / (1 - x * x / (eta * eta));
    Strand s;
    for (unsigned c = 0; c < 3; ++c) {
        double T = absorbing ? std::exp(-Spectrum{.1, .5, 1.3}[c] * chord) : 1.;
        s.power[0][c] = 1 - flux;
        double p = flux * flux * T;
        for (unsigned order = 1; order < 32; ++order) {
            s.power[order < 3 ? order : 3][c] += p;
            p *= T * (1 - flux);
        }
        for (auto lobe : s.power)
            s.total[c] += lobe[c];
    }
    for (unsigned j = 0; j < 4; ++j) {
        s.tilt[j] = std::asin(x) + (absorbing ? pi / 60 : 0) * std::array{-2, 1, 4, 0}[j];
        s.center[j] = pi / 2 + std::atan2(y, z) + j * (pi - 2 * std::atan2(y, eta * cos_t));
    }
    return s;
}

double luminance(Spectrum rgb) { return .2126 * rgb[0] + .7152 * rgb[1] + .0722 * rgb[2]; }

Spectrum angular(Strand const& s, double x, double phi) {
    constexpr double beta = .375;
    double           scale = .626657069 * (.265 * beta + 1.194 * beta * beta + 5.372 * std::pow(beta, 22));
    double           width = .363 + .203 + 3.7 / 1048576;
    Spectrum         rgb{};
    for (unsigned j = 0; j < 4; ++j) {
        double variance = width * width * std::array{1., .25, 4., 4.}[j];
        // Direct angular average of the spherical exponential, bypassing
        // the shader's scaled Bessel series and asymptotic approximation.
        double longitudinal = 0;
        for (unsigned k = 0; k < 64; ++k) {
            double dot = std::sqrt(1 - x * x) * std::cos(s.tilt[j]) * std::cos(k * pi / 32) - x * std::sin(s.tilt[j]);
            longitudinal += std::exp(dot / variance);
        }
        longitudinal /= 128 * variance * std::sinh(1 / variance);
        double d = std::remainder(phi - s.center[j], 2 * pi);
        double azimuth = j == 3 ? 1 / (2 * pi) : 1 / (4 * scale * std::pow(std::cosh(d / (2 * scale)), 2) * std::tanh(pi / (2 * scale)));
        for (unsigned c = 0; c < 3; ++c)
            rgb[c] += s.power[j][c] * longitudinal * azimuth;
    }
    return rgb;
}

TEST(RendererL3FiberGpu, AngularResponseEnergyAndDensity) {
    constexpr std::array views{Spectrum{0, 0, 1}, Spectrum{.6, 0, .8}, Spectrum{-.48, .64, .6}};
    auto                 samples = tajs::test::l3_probe("L3Fiber", 6 * 40960);
    unsigned             i = 0;
    for (unsigned scenario = 0; scenario < 6; ++scenario) {
        SCOPED_TRACE(scenario);
        auto s = strand(views[scenario % 3], scenario >= 3);
        for (unsigned rows : {64U, 128U}) {
            std::array<double, 4> integral{};
            unsigned              cols = 2 * rows;
            for (unsigned r = 0; r < rows; ++r)
                for (unsigned a = 0; a < cols; ++a) {
                    auto const& p = samples.at(i++);
                    for (unsigned c = 0; c < 4; ++c) {
                        ASSERT_TRUE(std::isfinite(p[c]) && p[c] >= 0) << i;
                        integral[c] += p[c];
                    }
                    if (rows == 128 && r % 8 == 4 && a % 8 == 4) {
                        SCOPED_TRACE(i - 1);
                        auto rgb = angular(s, (r + .5) * 2 / rows - 1, (a + .5) * 2 * pi / cols);
                        for (unsigned c = 0; c < 3; ++c)
                            ASSERT_NEAR(p[c], rgb[c], 2e-6 + 5e-5 * rgb[c]);
                        double pdf = luminance(rgb) / luminance(s.total);
                        ASSERT_NEAR(p[3], pdf, 2e-6 + 5e-5 * pdf);
                    }
                }
            for (unsigned c = 0; c < 4; ++c)
                EXPECT_NEAR(integral[c] * 4 * pi / (rows * cols), c == 3 ? 1 : s.total[c], rows == 64 ? .0006 : .0002);
        }
    }
}
} // namespace
