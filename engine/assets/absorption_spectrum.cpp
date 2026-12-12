#include "engine/assets/absorption_spectrum.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace tajs::assets {
namespace {
AbsorptionSpectrum::Samples scaled(pbrt_spectrum::Distribution const& distribution, float scale) {
    if (!(scale >= 0.F) || !std::isfinite(scale)) {
        throw std::invalid_argument("Absorption scale must be finite and nonnegative.");
    }
    AbsorptionSpectrum::Samples samples;
    for (std::size_t i = 0; i < samples.size(); ++i) {
        double const value = distribution.values[i] * scale;
        if (!(value >= 0.) || value > std::numeric_limits<float>::max()) {
            throw std::invalid_argument("Spectral absorption exceeds the supported coefficient range.");
        }
        samples[i] = static_cast<float>(value);
    }
    return samples;
}
} // namespace

AbsorptionSpectrum::AbsorptionSpectrum(Samples coefficients) : coefficients_(coefficients) {
    pbrt_spectrum::Distribution distribution;
    for (std::size_t i = 0; i < coefficients.size(); ++i) {
        if (!(coefficients[i] >= 0.F) || !std::isfinite(coefficients[i])) {
            throw std::invalid_argument("Spectral absorption needs finite nonnegative coefficients.");
        }
        distribution.values[i] = coefficients[i];
    }
    auto const color = pbrt_spectrum::to_rgb(distribution, pbrt_spectrum::Use::Coefficient);
    rgb_ = {std::max(0.F, color[0]), std::max(0.F, color[1]), std::max(0.F, color[2])};
}

AbsorptionSpectrum::AbsorptionSpectrum(pbrt_spectrum::Distribution const& distribution, float scale)
    : AbsorptionSpectrum(scaled(distribution, scale)) {}

bool AbsorptionSpectrum::matches(DirectX::XMFLOAT3 absorption, DirectX::XMFLOAT3 scattering) const {
    return scattering.x == 0.F && scattering.y == 0.F && scattering.z == 0.F && absorption.x == rgb_.x && absorption.y == rgb_.y &&
           absorption.z == rgb_.z;
}

DirectX::XMFLOAT3 AbsorptionSpectrum::transmittance(double const distance_m) const {
    if (!(distance_m >= 0.) || !std::isfinite(distance_m)) {
        throw std::invalid_argument("Absorption distance must be finite and nonnegative.");
    }
    pbrt_spectrum::Distribution transmitted;
    for (std::size_t i = 0; i < coefficients_.size(); ++i) {
        transmitted.values[i] = std::exp(-coefficients_[i] * distance_m);
    }
    auto const color = pbrt_spectrum::to_rgb(transmitted, pbrt_spectrum::Use::Reflectance);
    return {std::clamp(color[0], 0.F, 1.F), std::clamp(color[1], 0.F, 1.F), std::clamp(color[2], 0.F, 1.F)};
}
} // namespace tajs::assets
