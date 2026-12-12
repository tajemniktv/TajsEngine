#pragma once

#include <DirectXMath.h>

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace tajs::assets {
// X varies fastest. Each value is a nonnegative dimensionless multiplier
// for both coefficients of one medium, constant throughout the voxel.
class DensityGrid {
public:
    using Extent = std::array<std::uint32_t, 3>;
    static constexpr unsigned max_axis = 64;

    DensityGrid(Extent dimensions, std::vector<float> density);
    [[nodiscard]] Extent const& dimensions() const { return dimensions_; }
    [[nodiscard]] std::vector<float> const& density() const { return density_; }
    [[nodiscard]] float majorant() const { return majorant_; }

private:
    Extent             dimensions_;
    std::vector<float> density_;
    float              majorant_ = 0;
};

// The placement maps shape-local positions into [0,1)^3. Repeated instances
// share the grid but each instance gets its own world-to-unit transform.
struct DensityField {
    std::shared_ptr<DensityGrid const> grid;
    DirectX::XMFLOAT4X4                local_to_unit;
};

void validate_density_field(DensityField const& field);
} // namespace tajs::assets
