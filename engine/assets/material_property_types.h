#pragma once

#include <DirectXMath.h>

#include <cstddef>
#include <variant>

namespace tajs::assets {
enum class MaterialProperty {
    BaseColor,
    Roughness,
    Metallic,
    Emission,
    Opacity,
    AlphaCutoff,
    NormalScale,
    OcclusionStrength,
    DoubleSided,
    IndexOfRefraction,
    SpecularFactor,
    SpecularColor,
    Coat,
    CoatRoughness,
    CoatNormalScale,
    SheenColor,
    SheenRoughness,
    Transmission,
    Thickness,
    AttenuationColor,
    AttenuationDistance,
    DiffuseTransmission,
    DiffuseTransmissionColor,
    Dispersion,
    Unlit,
    AlphaBlend,
    BaseColorTexture,
    MetallicRoughnessTexture,
    NormalTexture,
    OcclusionTexture,
    EmissiveTexture,
    SpecularTexture,
    SpecularColorTexture,
    CoatTexture,
    CoatRoughnessTexture,
    CoatNormalTexture,
    SheenColorTexture,
    SheenRoughnessTexture,
    TransmissionTexture,
    ThicknessTexture,
    DiffuseTransmissionTexture,
    DiffuseTransmissionColorTexture,
    Count
};

using MaterialValue = std::variant<float, DirectX::XMFLOAT3, bool>;
inline constexpr auto material_property_count = static_cast<std::size_t>(MaterialProperty::Count);
inline constexpr auto material_texture_count = material_property_count - static_cast<std::size_t>(MaterialProperty::BaseColorTexture);
} // namespace tajs::assets
