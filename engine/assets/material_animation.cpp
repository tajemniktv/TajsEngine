#include "engine/assets/material_animation.h"

#include "engine/assets/material_edit.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace tajs::assets {
namespace {
struct Parameter {
    std::string_view path;
    MaterialProperty property;
    unsigned         components;
};

constexpr std::array parameters{
    Parameter{"pbrMetallicRoughness/baseColorFactor", MaterialProperty::BaseColor, 4U},
    Parameter{"pbrMetallicRoughness/roughnessFactor", MaterialProperty::Roughness, 1U},
    Parameter{"pbrMetallicRoughness/metallicFactor", MaterialProperty::Metallic, 1U},
    Parameter{"emissiveFactor", MaterialProperty::Emission, 3U},
    Parameter{"alphaCutoff", MaterialProperty::AlphaCutoff, 1U},
    Parameter{"normalTexture/scale", MaterialProperty::NormalScale, 1U},
    Parameter{"occlusionTexture/strength", MaterialProperty::OcclusionStrength, 1U},
    Parameter{"extensions/KHR_materials_emissive_strength/emissiveStrength", MaterialProperty::EmissionStrength, 1U},
    Parameter{"extensions/KHR_materials_ior/ior", MaterialProperty::IndexOfRefraction, 1U},
    Parameter{"extensions/KHR_materials_specular/specularFactor", MaterialProperty::SpecularFactor, 1U},
    Parameter{"extensions/KHR_materials_specular/specularColorFactor", MaterialProperty::SpecularColor, 3U},
    Parameter{"extensions/KHR_materials_clearcoat/clearcoatFactor", MaterialProperty::Coat, 1U},
    Parameter{"extensions/KHR_materials_clearcoat/clearcoatRoughnessFactor", MaterialProperty::CoatRoughness, 1U},
    Parameter{"extensions/KHR_materials_clearcoat/clearcoatNormalTexture/scale", MaterialProperty::CoatNormalScale, 1U},
    Parameter{"extensions/KHR_materials_sheen/sheenColorFactor", MaterialProperty::SheenColor, 3U},
    Parameter{"extensions/KHR_materials_sheen/sheenRoughnessFactor", MaterialProperty::SheenRoughness, 1U},
    Parameter{"extensions/KHR_materials_transmission/transmissionFactor", MaterialProperty::Transmission, 1U},
    Parameter{"extensions/KHR_materials_volume/thicknessFactor", MaterialProperty::Thickness, 1U},
    Parameter{"extensions/KHR_materials_volume/attenuationColor", MaterialProperty::AttenuationColor, 3U},
    Parameter{"extensions/KHR_materials_volume/attenuationDistance", MaterialProperty::AttenuationDistance, 1U},
    Parameter{"extensions/KHR_materials_diffuse_transmission/diffuseTransmissionFactor", MaterialProperty::DiffuseTransmission, 1U},
    Parameter{"extensions/KHR_materials_diffuse_transmission/diffuseTransmissionColorFactor", MaterialProperty::DiffuseTransmissionColor,
              3U},
    Parameter{"extensions/KHR_materials_dispersion/dispersion", MaterialProperty::Dispersion, 1U},
    Parameter{"extensions/KHR_materials_iridescence/iridescenceFactor", MaterialProperty::Iridescence, 1U},
    Parameter{"extensions/KHR_materials_iridescence/iridescenceIor", MaterialProperty::IridescenceIor, 1U},
    Parameter{"extensions/KHR_materials_iridescence/iridescenceThicknessMinimum", MaterialProperty::IridescenceThicknessMinimum, 1U},
    Parameter{"extensions/KHR_materials_iridescence/iridescenceThicknessMaximum", MaterialProperty::IridescenceThicknessMaximum, 1U},
    Parameter{"extensions/KHR_materials_anisotropy/anisotropyStrength", MaterialProperty::Anisotropy, 1U},
    Parameter{"extensions/KHR_materials_anisotropy/anisotropyRotation", MaterialProperty::AnisotropyRotation, 1U},
    Parameter{"extensions/KHR_materials_pbrSpecularGlossiness/diffuseFactor", MaterialProperty::BaseColor, 4U},
    Parameter{"extensions/KHR_materials_pbrSpecularGlossiness/specularFactor", MaterialProperty::SpecularColor, 3U},
    Parameter{"extensions/KHR_materials_pbrSpecularGlossiness/glossinessFactor", MaterialProperty::Glossiness, 1U},
    Parameter{"extensions/KHR_materials_retroreflection/retroreflectionFactor", MaterialProperty::Retroreflection, 1U},
    Parameter{"extensions/KHR_materials_scatter/scatterStrengthFactor", MaterialProperty::Scatter, 1U},
    Parameter{"extensions/KHR_materials_scatter/multiscatterColorFactor", MaterialProperty::MultiscatterColor, 3U},
    Parameter{"extensions/KHR_materials_scatter/scatterAnisotropy", MaterialProperty::ScatterAnisotropy, 1U},
};

struct TexturePath {
    std::string_view path;
    MaterialProperty property;
};

constexpr std::array textures{
    TexturePath{"pbrMetallicRoughness/baseColorTexture", MaterialProperty::BaseColorTexture},
    TexturePath{"pbrMetallicRoughness/metallicRoughnessTexture", MaterialProperty::MetallicRoughnessTexture},
    TexturePath{"normalTexture", MaterialProperty::NormalTexture},
    TexturePath{"occlusionTexture", MaterialProperty::OcclusionTexture},
    TexturePath{"emissiveTexture", MaterialProperty::EmissiveTexture},
    TexturePath{"extensions/KHR_materials_specular/specularTexture", MaterialProperty::SpecularTexture},
    TexturePath{"extensions/KHR_materials_specular/specularColorTexture", MaterialProperty::SpecularColorTexture},
    TexturePath{"extensions/KHR_materials_clearcoat/clearcoatTexture", MaterialProperty::CoatTexture},
    TexturePath{"extensions/KHR_materials_clearcoat/clearcoatRoughnessTexture", MaterialProperty::CoatRoughnessTexture},
    TexturePath{"extensions/KHR_materials_clearcoat/clearcoatNormalTexture", MaterialProperty::CoatNormalTexture},
    TexturePath{"extensions/KHR_materials_sheen/sheenColorTexture", MaterialProperty::SheenColorTexture},
    TexturePath{"extensions/KHR_materials_sheen/sheenRoughnessTexture", MaterialProperty::SheenRoughnessTexture},
    TexturePath{"extensions/KHR_materials_transmission/transmissionTexture", MaterialProperty::TransmissionTexture},
    TexturePath{"extensions/KHR_materials_volume/thicknessTexture", MaterialProperty::ThicknessTexture},
    TexturePath{"extensions/KHR_materials_diffuse_transmission/diffuseTransmissionTexture", MaterialProperty::DiffuseTransmissionTexture},
    TexturePath{"extensions/KHR_materials_diffuse_transmission/diffuseTransmissionColorTexture",
                MaterialProperty::DiffuseTransmissionColorTexture},
    TexturePath{"extensions/KHR_materials_iridescence/iridescenceTexture", MaterialProperty::IridescenceTexture},
    TexturePath{"extensions/KHR_materials_iridescence/iridescenceThicknessTexture", MaterialProperty::IridescenceThicknessTexture},
    TexturePath{"extensions/KHR_materials_anisotropy/anisotropyTexture", MaterialProperty::AnisotropyTexture},
    TexturePath{"extensions/KHR_materials_pbrSpecularGlossiness/diffuseTexture", MaterialProperty::BaseColorTexture},
    TexturePath{"extensions/KHR_materials_pbrSpecularGlossiness/specularGlossinessTexture", MaterialProperty::SpecularGlossinessTexture},
    TexturePath{"extensions/KHR_materials_retroreflection/retroreflectionTexture", MaterialProperty::RetroreflectionTexture},
    TexturePath{"extensions/KHR_materials_scatter/scatterStrengthTexture", MaterialProperty::ScatterTexture},
    TexturePath{"extensions/KHR_materials_scatter/multiscatterColorTexture", MaterialProperty::MultiscatterColorTexture},
};

enum class TransformPart { None, Offset, Scale, Rotation };
struct Address {
    MaterialProperty        property;
    unsigned                components;
    std::optional<unsigned> component;
    TransformPart           transform = TransformPart::None;
};

std::optional<Address> address(std::string_view path) {
    std::optional<unsigned> component;
    if (path.size() >= 2U && path[path.size() - 2U] == '/' && path.back() >= '0' && path.back() <= '3') {
        component = static_cast<unsigned>(path.back() - '0');
        path.remove_suffix(2U);
    }
    auto const make = [&](MaterialProperty property, unsigned count,
                          TransformPart transform = TransformPart::None) -> std::optional<Address> {
        if (component && (count == 1U || *component >= count)) {
            return {};
        }
        return Address{property, count, component, transform};
    };
    if (auto const found = std::ranges::find(parameters, path, &Parameter::path); found != parameters.end()) {
        return make(found->property, found->components);
    }
    constexpr std::string_view marker = "/extensions/KHR_texture_transform/";
    auto const                 separator = path.rfind(marker);
    if (separator == std::string_view::npos) {
        return {};
    }
    auto const texture = std::ranges::find(textures, path.substr(0U, separator), &TexturePath::path);
    if (texture == textures.end()) {
        return {};
    }
    auto const tail = path.substr(separator + marker.size());
    if (tail == "offset") {
        return make(texture->property, 2U, TransformPart::Offset);
    }
    if (tail == "scale") {
        return make(texture->property, 2U, TransformPart::Scale);
    }
    if (tail == "rotation") {
        return make(texture->property, 1U, TransformPart::Rotation);
    }
    return {};
}
} // namespace

std::optional<unsigned> gltf_material_property_components(std::string_view property) {
    if (auto const entry = address(property)) {
        return entry->component ? 1U : entry->components;
    }
    return {};
}

bool apply_gltf_material_property(SurfaceMaterial& material, std::string_view property, std::span<float const> values) {
    auto const entry = address(property);
    if (!entry || values.size() != (entry->component ? 1U : entry->components)) {
        throw std::invalid_argument("A material animation has an unsupported property or incorrect value shape.");
    }
    if (!std::ranges::all_of(values, [](float value) { return std::isfinite(value); })) {
        throw std::invalid_argument("Material animation values must be finite.");
    }
    SurfaceMaterial next = material;
    bool            changed = false;
    if (entry->transform != TransformPart::None) {
        auto       binding = material_texture(material, entry->property);
        auto const before = binding.transform;
        if (entry->transform == TransformPart::Rotation) {
            binding.transform.rotation = values.front();
        } else {
            auto& destination = entry->transform == TransformPart::Offset ? binding.transform.offset : binding.transform.scale;
            if (entry->component) {
                destination[*entry->component] = values.front();
            } else {
                std::ranges::copy(values, destination.begin());
            }
        }
        changed = before != binding.transform;
        material_detail::set_texture_binding(next, entry->property, std::move(binding));
    } else if (entry->components == 1U) {
        changed = material_detail::set_value(next, entry->property, values.front());
    } else {
        auto const            old = std::get<DirectX::XMFLOAT3>(material_property_value(material, entry->property));
        std::array<float, 4U> components{old.x, old.y, old.z, material.opacity};
        if (entry->component) {
            components[*entry->component] = values.front();
        } else {
            std::ranges::copy(values, components.begin());
        }
        changed = material_detail::set_value(next, entry->property, DirectX::XMFLOAT3{components[0U], components[1U], components[2U]});
        if (entry->components == 4U) {
            changed |= material_detail::set_value(next, MaterialProperty::Opacity, components[3U]);
        }
    }
    if (changed) {
        material = std::move(next);
    }
    return changed;
}
} // namespace tajs::assets
