#include "engine/assets/density_grid.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace tajs::assets {
DensityGrid::DensityGrid(Extent dimensions, std::vector<float> density) : dimensions_(dimensions), density_(std::move(density)) {
    if (!std::ranges::all_of(dimensions, [](unsigned d) { return d > 0 && d <= max_axis; }) ||
        dimensions[0] * dimensions[1] * dimensions[2] != density_.size()) {
        throw std::invalid_argument("A density grid needs 1–64 cells per axis and one density per cell.");
    }
    for (float value : density_) {
        if (!(value >= 0.F) || !std::isfinite(value)) {
            throw std::invalid_argument("Density grid samples must be finite and nonnegative.");
        }
        majorant_ = std::max(majorant_, value);
    }
}

void validate_density_field(DensityField const& field) {
    using namespace DirectX;
    auto const& m = field.local_to_unit;
    auto const  matrix = XMLoadFloat4x4(&m);
    float const determinant = XMVectorGetX(XMMatrixDeterminant(matrix));
    if (!field.grid || XMMatrixIsNaN(matrix) || XMMatrixIsInfinite(matrix) || m._14 != 0.F || m._24 != 0.F || m._34 != 0.F ||
        m._44 != 1.F || determinant == 0.F || !std::isfinite(determinant)) {
        throw std::invalid_argument("A density field needs a grid and a finite invertible affine placement.");
    }
}
} // namespace tajs::assets
