#pragma once

#include <DirectXMath.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace tajs::renderer {
// Octahedral SNORM15 x 2, followed by validity and negative-handedness bits.
// The all-zero word denotes an absent/degenerate tangent, not a direction.
inline std::uint32_t pack_ray_tangent(DirectX::XMFLOAT4 const tangent) {
    float const scale = std::abs(tangent.x) + std::abs(tangent.y) + std::abs(tangent.z);
    if (!(scale > 0.0F) || !std::isfinite(scale) || !std::isfinite(tangent.w) || tangent.w == 0.0F) {
        return 0U;
    }
    float x = tangent.x / scale;
    float y = tangent.y / scale;
    if (tangent.z < 0.0F) {
        float const folded_x = std::copysign(1.0F - std::abs(y), x);
        y = std::copysign(1.0F - std::abs(x), y);
        x = folded_x;
    }
    auto const encode = [](float value) { return static_cast<std::uint32_t>(std::lround(value * 16'383.0F)) & 0x7fffU; };
    return encode(x) | (encode(y) << 15U) | 0x4000'0000U | (tangent.w < 0.0F ? 0x8000'0000U : 0U);
}

inline DirectX::XMFLOAT4 unpack_ray_tangent(std::uint32_t code) {
    if ((code & 0x4000'0000U) == 0U) {
        return {};
    }
    auto const decode = [](std::uint32_t bits) {
        auto const magnitude = static_cast<std::int32_t>(bits & 0x7fffU);
        return static_cast<float>(magnitude >= 0x4000 ? magnitude - 0x8000 : magnitude) / 16'383.0F;
    };
    float       x = decode(code);
    float       y = decode(code >> 15U);
    float const z = 1.0F - std::abs(x) - std::abs(y);
    float const fold = std::clamp(-z, 0.0F, 1.0F);
    x += x >= 0.0F ? -fold : fold;
    y += y >= 0.0F ? -fold : fold;
    float const inverse = 1.0F / std::sqrt(x * x + y * y + z * z);
    return {x * inverse, y * inverse, z * inverse, (code & 0x8000'0000U) != 0U ? -1.0F : 1.0F};
}
} // namespace tajs::renderer
