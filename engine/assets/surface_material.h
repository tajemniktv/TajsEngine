#pragma once

#include <DirectXMath.h>

namespace tajs::assets {

struct SurfaceMaterial {
    DirectX::XMFLOAT3 base_color{0.55f, 0.45f, 0.35f};
    float roughness = 0.62f;
    float metallic = 0;
};

} // namespace tajs::assets
