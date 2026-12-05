#pragma once

#include <DirectXMath.h>

#include <array>
#include <cstdint>

namespace tajs::renderer
    {
    // Keep this payload in declaration order with materials/material-layers.slang.
    struct GpuMaterialLayers
        {
        DirectX::XMFLOAT4              dielectric{};
        DirectX::XMFLOAT4              coat{};
        DirectX::XMFLOAT4              sheen{};
        DirectX::XMFLOAT4              transmission{};
        DirectX::XMFLOAT4              attenuation{};
        DirectX::XMFLOAT4              diffuse_transmission{};
        std::array <std::uint32_t, 12> maps{};
        };

    static_assert(sizeof(GpuMaterialLayers) == 144 && alignof(GpuMaterialLayers) == 4);
    } // namespace tajs::renderer
