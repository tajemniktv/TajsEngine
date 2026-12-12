#pragma once

#include <array>
#include <optional>
#include <span>
#include <string_view>

namespace tajs::assets::pbrt_spectrum {
inline constexpr unsigned first_wavelength_nm = 360;
inline constexpr unsigned last_wavelength_nm = 830;
inline constexpr unsigned wavelength_count = last_wavelength_nm - first_wavelength_nm + 1;

// One-nanometre input samples. Non-scattering absorbers can retain the curve.
struct Distribution {
    std::array<double, wavelength_count> values{};
};
struct Sample {
    double wavelength_nm;
    double value;
};
enum class Use { Reflectance, Radiance, Coefficient };

[[nodiscard]] Distribution constant(double value);
// Authored samples are zero outside their specified wavelength interval, as in
// PBRT's file/parameter reader. Named tables use PBRT's endpoint extension.
[[nodiscard]] Distribution sampled(std::span<Sample const> values);
[[nodiscard]] std::optional<Distribution> named(std::string_view name);
[[nodiscard]] Distribution blackbody(double temperature_kelvin);

// Signed linear sRGB. Callers explicitly report any gamut clipping they apply.
[[nodiscard]] std::array<float, 3> to_rgb(Distribution const& spectrum, Use use);
using TransmissionWeights = std::array<std::array<float, 3>, wavelength_count>;
[[nodiscard]] TransmissionWeights const& d65_transmission_weights();
[[nodiscard]] std::array<float, 3> conductor_reflectance(Distribution const& eta, Distribution const& extinction);
[[nodiscard]] double photopic_mean(Distribution const& spectrum);
} // namespace tajs::assets::pbrt_spectrum
