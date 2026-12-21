#pragma once

#include <DirectXMath.h>

#include <cmath>
#include <cstdint>

namespace tajs::renderer {
inline std::uint32_t pack_ray_normal(DirectX::XMFLOAT3 const normal) {
    float const scale = std::abs(normal.x) + std::abs(normal.y) + std::abs(normal.z);
    if (!(scale > 0.0F) || !std::isfinite(scale)) {
        return 0x80008000U; // Reserved value outside the signed normalized range.
    }
    float x = normal.x / scale;
    float y = normal.y / scale;
    if (normal.z < 0.0F) {
        auto const folded_x = std::copysign(1.0F - std::abs(y), x < 0.0F ? -1.0F : 1.0F);
        y = std::copysign(1.0F - std::abs(x), y < 0.0F ? -1.0F : 1.0F);
        x = folded_x;
    }
    auto const encode = [](float const value) { return static_cast<std::uint16_t>(std::lround(value * 32'767.0F)); };
    return static_cast<std::uint32_t>(encode(x)) | (static_cast<std::uint32_t>(encode(y)) << 16);
}
} // namespace tajs::renderer
