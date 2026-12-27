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
    DirectX::XMFLOAT4             diffuse_transmission{}; // RGB tint and float-encoded material flags.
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
    DirectX::XMFLOAT3             multiscatter_color{};
    std::uint32_t                 coverage_seed{};
    std::array<std::uint32_t, 4U> scatter_maps{};              // Strength A, color RGB, retroreflection R, height R.
    DirectX::XMFLOAT4             medium_inside_absorption{};  // Sigma_a RGB, HG g.
    DirectX::XMFLOAT4             medium_inside_scattering{};  // Sigma_s RGB, oriented relative IOR (zero = legacy).
    DirectX::XMFLOAT4             medium_outside_absorption{}; // Sigma_a RGB, HG g.
    DirectX::XMFLOAT4             medium_outside_scattering{}; // Sigma_s RGB, reserved.
    DirectX::XMFLOAT4             masked_color_roughness{};    // Linear color RGB, perceptual roughness.
    DirectX::XMFLOAT4             masked_factors{};            // Metallic, normal scale, two reserved.
    std::array<std::uint32_t, 4U> masked_maps{};               // Linear red mask, color, packed roughness/metallic, normal.
    DirectX::XMFLOAT4             masked2_color_roughness{};
    DirectX::XMFLOAT4             masked2_factors{};
    std::array<std::uint32_t, 4U> masked2_maps{};
    std::array<std::uint32_t, 4U> modifier_metallic_maps{}; // Paint modifiers, substrate metallic, lower metallic, upper metallic.
    DirectX::XMFLOAT4             hair_absorption_beta_m{}; // Absorption RGB in inverse strand radii, longitudinal roughness.
    DirectX::XMFLOAT4             hair_beta_n_alpha{};      // Azimuthal roughness, scale angle in degrees, two reserved.
};
static_assert(sizeof(GpuAdvancedMaterial) == 304U && alignof(GpuAdvancedMaterial) == 4U);
static_assert(offsetof(GpuAdvancedMaterial, maps) == 32U);
static_assert(offsetof(GpuAdvancedMaterial, scatter_retroreflection) == 48U);
static_assert(offsetof(GpuAdvancedMaterial, multiscatter_color) == 64U);
static_assert(offsetof(GpuAdvancedMaterial, coverage_seed) == 76U);
static_assert(offsetof(GpuAdvancedMaterial, scatter_maps) == 80U);
static_assert(offsetof(GpuAdvancedMaterial, medium_inside_absorption) == 96U);
static_assert(offsetof(GpuAdvancedMaterial, medium_inside_scattering) == 112U);
static_assert(offsetof(GpuAdvancedMaterial, medium_outside_absorption) == 128U);
static_assert(offsetof(GpuAdvancedMaterial, medium_outside_scattering) == 144U);
static_assert(offsetof(GpuAdvancedMaterial, masked_color_roughness) == 160U);
static_assert(offsetof(GpuAdvancedMaterial, masked_maps) == 192U);
static_assert(offsetof(GpuAdvancedMaterial, hair_absorption_beta_m) == 272U);
static_assert(offsetof(GpuAdvancedMaterial, hair_beta_n_alpha) == 288U);
} // namespace tajs::renderer
