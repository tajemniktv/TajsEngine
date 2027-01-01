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
    EmissionStrength,
    Iridescence,
    IridescenceIor,
    IridescenceThicknessMinimum,
    IridescenceThicknessMaximum,
    Anisotropy,
    AnisotropyRotation,
    SpecularGlossiness,
    Glossiness,
    Retroreflection,
    Scatter,
    MultiscatterColor,
    ScatterAnisotropy,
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
    IridescenceTexture,
    IridescenceThicknessTexture,
    AnisotropyTexture,
    SpecularGlossinessTexture,
    RetroreflectionTexture,
    ScatterTexture,
    MultiscatterColorTexture,
    // Append properties to preserve existing animation and override-mask indices.
    BumpTexture,
    BumpScale,
    InterfaceIor,
    InterfaceThin,
    NullInterface,
    MediumInterface,
    MediumInsideAbsorption,
    MediumInsideScattering,
    MediumInsideAnisotropy,
    MediumOutsideAbsorption,
    MediumOutsideScattering,
    MediumOutsideAnisotropy,
    Hair,
    HairAbsorption,
    HairBetaM,
    HairBetaN,
    HairAlphaDegrees,
    DisplacementSteps,
    RecessedDisplacement,
    Count
};

using MaterialValue = std::variant<float, DirectX::XMFLOAT3, bool>;
inline constexpr auto material_property_count = static_cast<std::size_t>(MaterialProperty::Count);
inline constexpr auto material_texture_count =
    static_cast<std::size_t>(MaterialProperty::BumpTexture) - static_cast<std::size_t>(MaterialProperty::BaseColorTexture) + 1U;

constexpr bool is_material_texture(MaterialProperty property) {
    return property >= MaterialProperty::BaseColorTexture && property <= MaterialProperty::BumpTexture;
}
} // namespace tajs::assets
