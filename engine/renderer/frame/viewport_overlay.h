#pragma once

#include <DirectXMath.h>

#include <array>
#include <cstdint>

namespace tajs::renderer
    {
    struct OverlayTriangle
        {
        // Post-tonemap clip coordinates. The low byte of rgba is red.
        std::array <DirectX::XMFLOAT2, 3> corners;
        std::uint32_t                     rgba;
        };
    } // namespace tajs::renderer
