#pragma once

#include <DirectXMath.h>
#include <span>
#include <vector>

namespace tajs::assets {
// Local triangle soup, three positions per face. Each output is a point
// cloud for a Jolt convex hull, in stable source-component and split order.
[[nodiscard]] std::vector<std::vector<DirectX::XMFLOAT3>> decompose(std::span<DirectX::XMFLOAT3 const> triangles);
}
