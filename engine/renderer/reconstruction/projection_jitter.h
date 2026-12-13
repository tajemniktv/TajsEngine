#pragma once

#include <DirectXMath.h>

namespace tajs::renderer {
// Jitter is a displacement of the projected image, in render pixels (+Y down).
// Use the display aspect to build the unjittered projection, never to scale the
// offset. The clip translation multiplies W in perspective and orthographic.
struct ProjectionJitter {
    unsigned width, height;

    [[nodiscard]] DirectX::XMMATRIX apply(DirectX::XMMATRIX const& projection, DirectX::XMFLOAT2 pixels) const {
        return projection *
               DirectX::XMMatrixTranslation(2.F * pixels.x / static_cast<float>(width), -2.F * pixels.y / static_cast<float>(height), 0.F);
    }

    [[nodiscard]] DirectX::XMFLOAT2 measure(DirectX::XMMATRIX const& projection, DirectX::XMMATRIX const& stable) const {
        DirectX::XMFLOAT4X4 image{}, base{};
        DirectX::XMStoreFloat4x4(&image, projection);
        DirectX::XMStoreFloat4x4(&base, stable);
        bool const perspective = base._44 == 0.F;
        return {(perspective ? image._31 - base._31 : image._41 - base._41) * static_cast<float>(width) * .5F,
                (perspective ? base._32 - image._32 : base._42 - image._42) * static_cast<float>(height) * .5F};
    }
};
} // namespace tajs::renderer
