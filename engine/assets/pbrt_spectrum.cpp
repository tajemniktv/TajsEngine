#include "engine/assets/pbrt_spectrum.h"
#include "thirdparty/pbrt_spectra/spectrum_data.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace tajs::assets::pbrt_spectrum {
namespace {
constexpr double cie_y_integral = 106.856895;
using Matrix = std::array<std::array<double, 3>, 3>;

void check_value(double value) {
    if (!std::isfinite(value) || value < 0) {
        throw std::invalid_argument("PBRT spectra require finite nonnegative values.");
    }
}

Distribution table(std::span<double const> interleaved) {
    if (interleaved.size() < 4 || interleaved.size() % 2 != 0) {
        throw std::logic_error("Invalid built-in PBRT spectrum table.");
    }
    Distribution result;
    std::size_t  segment = 0;
    for (unsigned i = 0; i < wavelength_count; ++i) {
        double const wavelength = first_wavelength_nm + i;
        while (segment + 4 < interleaved.size() && interleaved[segment + 2] < wavelength) {
            segment += 2;
        }
        double const t = std::clamp((wavelength - interleaved[segment]) / (interleaved[segment + 2] - interleaved[segment]), 0.0, 1.0);
        result.values[i] = std::lerp(interleaved[segment + 1], interleaved[segment + 3], t);
    }
    return result;
}

Matrix inverse(Matrix const& a) {
    double const determinant = a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
                               a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
    Matrix       result{};
    for (unsigned i = 0; i < 3; ++i) {
        for (unsigned j = 0; j < 3; ++j) {
            unsigned const a0 = (j + 1) % 3, a1 = (j + 2) % 3, b0 = (i + 1) % 3, b1 = (i + 2) % 3;
            result[i][j] = (a[a0][b0] * a[a1][b1] - a[a0][b1] * a[a1][b0]) / determinant;
        }
    }
    return result;
}

struct Colorimetry {
    Distribution d65;
    Matrix       rgb_from_xyz;
    double       d65_y_integral = 0;
};

Colorimetry const& colorimetry() {
    static auto const value = [] {
        static_assert(std::size(data::CIE_X) == wavelength_count && std::size(data::CIE_Y) == wavelength_count &&
                      std::size(data::CIE_Z) == wavelength_count && std::size(data::CIE_lambda) == wavelength_count);
        Colorimetry           result{table(data::CIE_Illum_D6500), {}};
        std::array<double, 3> white{};
        for (unsigned i = 0; i < wavelength_count; ++i) {
            white[0] += data::CIE_X[i] * result.d65.values[i];
            white[1] += data::CIE_Y[i] * result.d65.values[i];
            white[2] += data::CIE_Z[i] * result.d65.values[i];
        }
        result.d65_y_integral = white[1];
        for (auto& component : white) {
            component /= result.d65_y_integral;
        }
        // Derive the matrix from the sRGB primaries and the same integrated D65
        // white used for the spectrum. A neutral reflector therefore stays neutral
        // without per-channel color correction or rounded-matrix white drift.
        Matrix primaries{
            {{.64 / .33, .30 / .60, .15 / .06}, {1, 1, 1}, {(1 - .64 - .33) / .33, (1 - .30 - .60) / .60, (1 - .15 - .06) / .06}}};
        auto const xyz_from_primaries = inverse(primaries);
        for (unsigned column = 0; column < 3; ++column) {
            double scale = 0;
            for (unsigned j = 0; j < 3; ++j) {
                scale += xyz_from_primaries[column][j] * white[j];
            }
            for (auto& row : primaries) {
                row[column] *= scale;
            }
        }
        result.rgb_from_xyz = inverse(primaries);
        return result;
    }();
    return value;
}
} // namespace

Distribution constant(double value) {
    check_value(value);
    Distribution result;
    result.values.fill(value);
    return result;
}

Distribution sampled(std::span<Sample const> values) {
    if (values.empty()) {
        throw std::invalid_argument("PBRT sampled spectra require wavelength/value pairs.");
    }
    double previous = 0;
    for (auto const& sample : values) {
        if (!std::isfinite(sample.wavelength_nm) || sample.wavelength_nm <= previous) {
            throw std::invalid_argument("PBRT spectral wavelengths must be positive, finite and strictly increasing.");
        }
        check_value(sample.value);
        previous = sample.wavelength_nm;
    }
    Distribution result;
    std::size_t  segment = 0;
    for (unsigned i = 0; i < wavelength_count; ++i) {
        double const wavelength = first_wavelength_nm + i;
        if (wavelength < values.front().wavelength_nm || wavelength > values.back().wavelength_nm) {
            continue;
        }
        while (segment + 2 < values.size() && values[segment + 1].wavelength_nm < wavelength) {
            ++segment;
        }
        if (values.size() == 1) {
            result.values[i] = values.front().value;
        } else {
            auto const&  a = values[segment];
            auto const&  b = values[segment + 1];
            double const t = (wavelength - a.wavelength_nm) / (b.wavelength_nm - a.wavelength_nm);
            result.values[i] = std::lerp(a.value, b.value, t);
        }
    }
    return result;
}

std::optional<Distribution> named(std::string_view name) {
    auto const found = std::ranges::find(data::named_spectra, name, &data::NamedSpectrum::name);
    if (found == std::end(data::named_spectra)) {
        return {};
    }
    auto result = table(found->wavelength_values);
    if (found->normalize_luminance) {
        double y = 0;
        for (unsigned i = 0; i < wavelength_count; ++i) {
            y += result.values[i] * data::CIE_Y[i];
        }
        double const normalization = cie_y_integral / y;
        for (auto& value : result.values) {
            value *= normalization;
        }
    }
    return result;
}

Distribution blackbody(double temperature_kelvin) {
    if (!std::isfinite(temperature_kelvin) || temperature_kelvin <= 0) {
        throw std::invalid_argument("PBRT blackbody temperature must be finite and greater than zero kelvin.");
    }
    // Normalized Planck law with PBRT-v4's physical constants and Wien peak.
    // A logarithmic form avoids overflow for cold or very hot sources. PBRT-v4
    // uses one temperature; source intensity remains the separate `scale` value.
    constexpr double c2 = 6.62606957e-34 * 299792458.0 / 1.3806488e-23;
    constexpr double wien_peak = 2.8977721e-3;
    double const     log_peak_wavelength = std::log(wien_peak) - std::log(temperature_kelvin);
    auto const       log_expm1 = [](double x) { return x > 50 ? x : std::log(std::expm1(x)); };
    double const     peak_log_denominator = log_expm1(c2 / wien_peak);
    Distribution     result;
    for (unsigned i = 0; i < wavelength_count; ++i) {
        double const wavelength = (first_wavelength_nm + i) * 1e-9;
        double const log_ratio =
            5 * (log_peak_wavelength - std::log(wavelength)) + peak_log_denominator - log_expm1(c2 / (wavelength * temperature_kelvin));
        result.values[i] = std::exp(log_ratio);
    }
    return result;
}

std::array<float, 3> to_rgb(Distribution const& spectrum, Use use) {
    auto const&           data = colorimetry();
    std::array<double, 3> xyz{};
    for (unsigned i = 0; i < wavelength_count; ++i) {
        check_value(spectrum.values[i]);
        double const weight = use != Use::Radiance ? data.d65.values[i] / data.d65_y_integral : 1 / cie_y_integral;
        double const value = spectrum.values[i] * weight;
        xyz[0] += value * pbrt_spectrum::data::CIE_X[i];
        xyz[1] += value * pbrt_spectrum::data::CIE_Y[i];
        xyz[2] += value * pbrt_spectrum::data::CIE_Z[i];
    }
    std::array<float, 3> rgb{};
    for (unsigned i = 0; i < 3; ++i) {
        double value = 0;
        for (unsigned j = 0; j < 3; ++j) {
            value += data.rgb_from_xyz[i][j] * xyz[j];
        }
        if (!std::isfinite(value) || std::abs(value) > std::numeric_limits<float>::max()) {
            throw std::invalid_argument("PBRT spectral RGB conversion exceeds native float range.");
        }
        rgb[i] = static_cast<float>(value);
    }
    return rgb;
}

TransmissionWeights const& d65_transmission_weights() {
    static auto const weights = [] {
        TransmissionWeights result{};
        auto const&         color = colorimetry();
        for (unsigned i = 0; i < wavelength_count; ++i) {
            double const d65 = color.d65.values[i] / color.d65_y_integral;
            for (unsigned c = 0; c < 3; ++c) {
                auto const& row = color.rgb_from_xyz[c];
                result[i][c] = static_cast<float>(d65 * (row[0] * data::CIE_X[i] + row[1] * data::CIE_Y[i] + row[2] * data::CIE_Z[i]));
            }
        }
        return result;
    }();
    return weights;
}

std::array<float, 3> conductor_reflectance(Distribution const& eta, Distribution const& extinction) {
    Distribution reflectance;
    for (unsigned i = 0; i < wavelength_count; ++i) {
        double const n = eta.values[i], k = extinction.values[i];
        check_value(n);
        check_value(k);
        double const scale = std::max({n, k, 1.0});
        double const a = n / scale, b = k / scale, one = 1 / scale;
        reflectance.values[i] = ((a - one) * (a - one) + b * b) / ((a + one) * (a + one) + b * b);
    }
    return to_rgb(reflectance, Use::Reflectance);
}

double photopic_mean(Distribution const& spectrum) {
    auto const& values = colorimetry();
    double      result = 0;
    for (unsigned i = 0; i < wavelength_count; ++i) {
        check_value(spectrum.values[i]);
        result += spectrum.values[i] * values.d65.values[i] * data::CIE_Y[i];
    }
    return result / values.d65_y_integral;
}
} // namespace tajs::assets::pbrt_spectrum
