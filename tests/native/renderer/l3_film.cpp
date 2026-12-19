#include "tests/support/l3_probe.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <iostream>

namespace {
using Rgb = std::array<double, 3>;
constexpr Rgb substrate{.65, .25, .1};

// Numerically integrate each Gaussian of the Khronos two-harmonic
// sensitivity fit in frequency space instead of using the shader's
// closed Fourier transform. This tests the RGB fit, not measured spectra.
Rgb sensitivity(double distance) {
    constexpr double pi = std::numbers::pi;
    auto             gaussian = [&](double amplitude, double center, double width) {
        constexpr unsigned count = 256;
        constexpr double   step = 16. / count;
        double             sigma = std::sqrt(2 * width);
        double             sum = 0;
        for (unsigned j = 0; j < count; ++j) {
            double u = (j + .5) * step - 8;
            double frequency = center + sigma * u;
            sum += std::exp(-.5 * u * u) * std::cos(2 * pi * distance * 1e-9 * frequency);
        }
        return amplitude * sum * step * std::sqrt(width) / 1.0685e-7;
    };
    double x = gaussian(5.4856e-13, 1.6810e6, 4.3278e9) + gaussian(9.7470e-14, 2.2399e6, 4.5282e9);
    double y = gaussian(4.4201e-13, 1.7953e6, 9.3046e9);
    double z = gaussian(5.2481e-13, 2.2084e6, 6.6121e9);
    return {3.2404542 * x - 1.5371385 * y - .4985314 * z, -.969266 * x + 1.8760108 * y + .041556 * z,
            .0556434 * x - .2040259 * y + 1.0572252 * z};
}

Rgb film(double mu, double nm, double amount) {
    constexpr double eta = 1.3;
    auto             schlick = [](double f, double cosine) { return f + (1 - f) * std::pow(1 - cosine, 5); };
    double           cosine = std::sqrt(eta * eta - 1 + mu * mu) / eta;
    double           top = schlick(std::pow((eta - 1) / (eta + 1), 2), mu);
    double           distance = 2 * nm * eta * cosine;
    auto             first = sensitivity(distance), second = sensitivity(2 * distance);
    Rgb              result{};
    for (unsigned k = 0; k < 3; ++k) {
        double plain = schlick(substrate[k], mu);
        double root = std::sqrt(substrate[k]);
        double n = (1 + root) / (1 - root);
        double bottom = schlick(std::pow((n - eta) / (n + eta), 2), cosine);
        double round = top * bottom;
        double leakage = 0;
        double term = (1 - top) * (1 - top) * bottom;
        for (unsigned bounce = 0; bounce < 128; ++bounce) {
            leakage += term;
            term *= round;
        }
        // All three equivalent substrate indices exceed the film IOR.
        // A phase reversal negates only the odd harmonic.
        double harmonics = round * second[k] - std::sqrt(round) * first[k];
        double coated = top + leakage + 2 * (leakage + top - 1) * harmonics;
        result[k] = nm == 0 ? plain : std::lerp(plain, std::max(coated, 0.), amount);
    }
    return result;
}

// Projected microfacet area is uniform in the GGX slope CDF. Integrate
// masking and Fresnel in this measure independently of the shader Jacobian.
Rgb furnace(double r) {
    constexpr double      v = .125, pi = std::numbers::pi;
    constexpr unsigned    side = 512;
    std::array<Rgb, 1025> fit{};
    for (unsigned j = 0; j < fit.size(); ++j)
        fit[j] = film(j / 1024., 800, 1);
    double alpha = r * r;
    auto   lambda = [&](double z) { return .5 * (std::hypot(1., alpha * std::sqrt(std::max(0., 1 - z * z)) / z) - 1); };
    Rgb    sum{};
    for (unsigned j = 0; j < side; ++j) {
        double theta = (j + .5) * pi / (2 * side);
        double slope = alpha * std::tan(theta);
        double nh = 1 / std::hypot(1., slope);
        double weight = std::sin(2 * theta) * pi / (2 * side * side);
        for (unsigned i = 0; i < side; ++i) {
            double vh = nh * (v + std::sqrt(1 - v * v) * slope * std::cos(2 * pi * (i + .5) / side));
            double l = 2 * vh * nh - v;
            if (l <= 0)
                continue;
            double fraction = weight * vh / (v * nh * (1 + lambda(v) + lambda(l)));
            auto   k = std::min(unsigned(vh * 1024), 1023U);
            for (unsigned c = 0; c < 3; ++c)
                sum[c] += fraction * std::lerp(fit[k][c], fit[k + 1][c], vh * 1024 - k);
        }
    }
    return sum;
}

TEST(RendererL3FilmGpu, SpectralFitAndLimits) {
    constexpr std::array thickness{0., 100., 375., 800.};
    constexpr Rgb        anchor{.4829327006774034, .08270493244194561, .01522633728069662};
    auto                 normal = film(1, 100, 1);
    for (unsigned k = 0; k < 3; ++k)
        ASSERT_NEAR(normal[k], anchor[k], 1e-10);
    constexpr unsigned stride = 128 * 128 + 256 * 256;
    auto               data = tajs::test::l3_probe("L3Film", 108 + 4 * stride);
    for (unsigned i = 0; i < 108; ++i) {
        SCOPED_TRACE(i);
        auto expected = film(double(i % 9) / 8, thickness[(i / 9) % 4], double(i / 36) / 2);
        ASSERT_EQ(data[i][3], 1.F);
        for (unsigned k = 0; k < 3; ++k) {
            EXPECT_GE(data[i][k], 0.F);
            // The two-harmonic RGB approximation overshoots in red here.
            if (i == 100 && k == 0)
                EXPECT_NEAR(data[i][k], 1.03903245, 1e-5);
            else
                EXPECT_LE(data[i][k], 1.00001F);
            EXPECT_NEAR(data[i][k], expected[k], 1e-5);
        }
    }
    unsigned offset = 108;
    for (double r : {.045, .1, .25, .75}) {
        SCOPED_TRACE(r);
        auto reference = furnace(r);
        Rgb  prior{};
        for (unsigned side : {128U, 256U}) {
            Rgb sum{};
            for (unsigned i = 0; i < side * side; ++i) {
                auto const& pixel = data.at(offset++);
                ASSERT_EQ(pixel[3], 1);
                for (unsigned k = 0; k < 3; ++k) {
                    ASSERT_TRUE(std::isfinite(pixel[k]) && pixel[k] >= 0);
                    sum[k] += double(pixel[k]) / (side * side);
                }
            }
            if (side == 256) {
                std::cout << "Film roughness=" << r << " RGB=" << sum[0] << "," << sum[1] << "," << sum[2]
                          << " reference red=" << reference[0] << '\n';
                for (unsigned k = 0; k < 3; ++k) {
                    EXPECT_NEAR(sum[k], prior[k], .001);
                    EXPECT_NEAR(sum[k], reference[k], .0005);
                    if (reference[k] > 1.0005)
                        EXPECT_GT(sum[k], 1.);
                    else
                        EXPECT_LE(sum[k], 1.001);
                }
            }
            prior = sum;
        }
    }
}
} // namespace
