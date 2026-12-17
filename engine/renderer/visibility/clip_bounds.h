#pragma once

#include "engine/scene/render_world.h"

namespace tajs::renderer {
inline bool in_view(scene::Bounds const& box, DirectX::FXMMATRIX view_projection) {
    using namespace DirectX;
    // Reject only when every corner lies outside the same clip plane.
    unsigned outside = 63U;
    for (unsigned i = 0; i < 8; ++i) {
        XMFLOAT4 p{};
        XMStoreFloat4(&p, XMVector3Transform(
                              XMVectorSet(i & 1 ? box.max.x : box.min.x, i & 2 ? box.max.y : box.min.y, i & 4 ? box.max.z : box.min.z, 1),
                              view_projection));
        outside &= (p.x < -p.w ? 1U : 0U) | (p.x > p.w ? 2U : 0U) | (p.y < -p.w ? 4U : 0U) | (p.y > p.w ? 8U : 0U) | (p.z < 0 ? 16U : 0U) |
                   (p.z > p.w ? 32U : 0U);
        if (outside == 0) {
            return true;
        }
    }
    return false;
}
} // namespace tajs::renderer
