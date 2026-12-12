#pragma once

#include "engine/assets/pbrt_spectrum.h"

#include <DirectXMath.h>

#include <array>

namespace tajs::assets {
// A measured absorption curve for a single, non-scattering segment.
// The ordinary RGB coefficients remain editable and serve as the control.
class AbsorptionSpectrum {
public:
    using Samples = std::array<float, pbrt_spectrum::wavelength_count>;
    explicit AbsorptionSpectrum(Samples coefficients);
    AbsorptionSpectrum(pbrt_spectrum::Distribution const& distribution, float scale);

    [[nodiscard]] Samples const& coefficients() const { return coefficients_; }
    [[nodiscard]] DirectX::XMFLOAT3 rgb() const { return rgb_; }
    [[nodiscard]] bool matches(DirectX::XMFLOAT3 absorption, DirectX::XMFLOAT3 scattering) const;
    [[nodiscard]] DirectX::XMFLOAT3 transmittance(double distance_m) const;

private:
    Samples           coefficients_;
    DirectX::XMFLOAT3 rgb_;
};
} // namespace tajs::assets
