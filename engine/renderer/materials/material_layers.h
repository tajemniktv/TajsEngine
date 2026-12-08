#pragma once

#include <DirectXMath.h>

#include <array>
#include <cstddef>
#include <cstdint>

namespace tajs::renderer {
// Keep this payload in declaration order with materials/material-layers.slang.
struct GpuMaterialLayers {
    DirectX::XMFLOAT4             dielectric{};
    DirectX::XMFLOAT4             coat{};
    DirectX::XMFLOAT4             sheen{};
    DirectX::XMFLOAT4             transmission{};
    DirectX::XMFLOAT4             attenuation{};
    DirectX::XMFLOAT4             diffuse_transmission{}; // RGB tint; W holds float-encoded flags: unlit=1, alpha blend=2.
    std::array<std::uint32_t, 12> maps{};
};

static_assert(sizeof(GpuMaterialLayers) == 144 && alignof(GpuMaterialLayers) == 4);

// Indexed by the original scene row, never a compacted draw index. Extensions
// live outside the input-assembler payload so new layers do not exhaust its
// element limit or duplicate instance transform data.
struct GpuAdvancedMaterial {
    DirectX::XMFLOAT4             iridescence{};           // Factor, film IOR, black/white thickness in nm.
    DirectX::XMFLOAT4             anisotropy_glossiness{}; // Strength, rotation, glossiness, exact float workflow bitset.
    std::array<std::uint32_t, 4U> maps{};
    DirectX::XMFLOAT4             scatter_retroreflection{}; // Scatter strength, phase g, retroreflection, bump height in metres.
    DirectX::XMFLOAT4             multiscatter_color{};
    std::array<std::uint32_t, 4U> scatter_maps{}; // Strength A, color RGB, retroreflection R, height R.
};
static_assert(sizeof(GpuAdvancedMaterial) == 96U && alignof(GpuAdvancedMaterial) == 4U);
static_assert(offsetof(GpuAdvancedMaterial, maps) == 32U);
static_assert(offsetof(GpuAdvancedMaterial, scatter_retroreflection) == 48U);
static_assert(offsetof(GpuAdvancedMaterial, multiscatter_color) == 64U);
static_assert(offsetof(GpuAdvancedMaterial, scatter_maps) == 80U);
} // namespace tajs::renderer
