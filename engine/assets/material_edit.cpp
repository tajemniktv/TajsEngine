#include "engine/assets/material_edit.h"
#include "engine/assets/density_grid.h"
#include "engine/core/units.h"

#include <cmath>
#include <format>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace tajs::assets {
namespace {
using assets::SurfaceMaterial;
using assets::TextureAddress;
using assets::TextureBinding;
using DirectX::XMFLOAT3;
using namespace material_detail;

constexpr auto first_texture = index(MaterialProperty::BaseColorTexture);
using Member =
    std::variant<XMFLOAT3 SurfaceMaterial::*, float SurfaceMaterial::*, bool SurfaceMaterial::*, TextureBinding SurfaceMaterial::*>;
constexpr std::array<Member, material_property_count> members{
    &SurfaceMaterial::base_color,
    &SurfaceMaterial::roughness,
    &SurfaceMaterial::metallic,
    &SurfaceMaterial::emission,
    &SurfaceMaterial::opacity,
    &SurfaceMaterial::alpha_cutoff,
    &SurfaceMaterial::normal_scale,
    &SurfaceMaterial::occlusion_strength,
    &SurfaceMaterial::double_sided,
    &SurfaceMaterial::index_of_refraction,
    &SurfaceMaterial::specular_factor,
    &SurfaceMaterial::specular_color,
    &SurfaceMaterial::coat,
    &SurfaceMaterial::coat_roughness,
    &SurfaceMaterial::coat_normal_scale,
    &SurfaceMaterial::sheen_color,
    &SurfaceMaterial::sheen_roughness,
    &SurfaceMaterial::transmission,
    &SurfaceMaterial::thickness_m,
    &SurfaceMaterial::attenuation_color,
    &SurfaceMaterial::attenuation_distance_m,
    &SurfaceMaterial::diffuse_transmission,
    &SurfaceMaterial::diffuse_transmission_color,
    &SurfaceMaterial::dispersion,
    &SurfaceMaterial::unlit,
    &SurfaceMaterial::alpha_blend,
    &SurfaceMaterial::emission_strength,
    &SurfaceMaterial::iridescence,
    &SurfaceMaterial::iridescence_ior,
    &SurfaceMaterial::iridescence_thickness_min_nm,
    &SurfaceMaterial::iridescence_thickness_max_nm,
    &SurfaceMaterial::anisotropy,
    &SurfaceMaterial::anisotropy_rotation,
    &SurfaceMaterial::specular_glossiness,
    &SurfaceMaterial::glossiness,
    &SurfaceMaterial::retroreflection,
    &SurfaceMaterial::scatter,
    &SurfaceMaterial::multiscatter_color,
    &SurfaceMaterial::scatter_anisotropy,
    &SurfaceMaterial::base_color_texture,
    &SurfaceMaterial::metallic_roughness_texture,
    &SurfaceMaterial::normal_texture,
    &SurfaceMaterial::occlusion_texture,
    &SurfaceMaterial::emissive_texture,
    &SurfaceMaterial::specular_texture,
    &SurfaceMaterial::specular_color_texture,
    &SurfaceMaterial::coat_texture,
    &SurfaceMaterial::coat_roughness_texture,
    &SurfaceMaterial::coat_normal_texture,
    &SurfaceMaterial::sheen_color_texture,
    &SurfaceMaterial::sheen_roughness_texture,
    &SurfaceMaterial::transmission_texture,
    &SurfaceMaterial::thickness_texture,
    &SurfaceMaterial::diffuse_transmission_texture,
    &SurfaceMaterial::diffuse_transmission_color_texture,
    &SurfaceMaterial::iridescence_texture,
    &SurfaceMaterial::iridescence_thickness_texture,
    &SurfaceMaterial::anisotropy_texture,
    &SurfaceMaterial::specular_glossiness_texture,
    &SurfaceMaterial::retroreflection_texture,
    &SurfaceMaterial::scatter_texture,
    &SurfaceMaterial::multiscatter_color_texture,
    &SurfaceMaterial::bump_texture,
    &SurfaceMaterial::bump_scale,
    &SurfaceMaterial::interface_ior,
    &SurfaceMaterial::interface_thin,
    &SurfaceMaterial::null_interface,
    &SurfaceMaterial::medium_interface,
    &SurfaceMaterial::medium_inside_absorption,
    &SurfaceMaterial::medium_inside_scattering,
    &SurfaceMaterial::medium_inside_anisotropy,
    &SurfaceMaterial::medium_outside_absorption,
    &SurfaceMaterial::medium_outside_scattering,
    &SurfaceMaterial::medium_outside_anisotropy,
    &SurfaceMaterial::hair,
    &SurfaceMaterial::hair_absorption,
    &SurfaceMaterial::hair_beta_m,
    &SurfaceMaterial::hair_beta_n,
    &SurfaceMaterial::hair_alpha_degrees,
    &SurfaceMaterial::displacement_steps,
};

template <typename T> bool equal(T const& left, T const& right) { return left == right; }

bool equal(XMFLOAT3 left, XMFLOAT3 right) { return left.x == right.x && left.y == right.y && left.z == right.z; }

TextureBinding SurfaceMaterial::* texture_member(MaterialProperty const property) {
    if (!is_texture(property)) {
        throw std::invalid_argument("Expected a material texture slot.");
    }
    return std::get<TextureBinding SurfaceMaterial::*>(members[index(property)]);
}

void validate(float const amount, MaterialProperty const property) {
    if (!std::isfinite(amount)) {
        throw std::runtime_error("Enter a finite material value.");
    }
    switch (material_property_metadata(property).range) {
        case MaterialPropertyRange::Finite:
        case MaterialPropertyRange::NotNumeric:
            return;
        case MaterialPropertyRange::IndexOfRefraction:
            if (amount != 0.0F && amount < 1.0F) {
                throw std::runtime_error("Index of refraction must be at least 1, or 0 for the glTF compatibility mode.");
            }
            return;
        case MaterialPropertyRange::FilmIndexOfRefraction:
            if (amount < 1.0F) {
                throw std::runtime_error("The thin-film index of refraction must be at least 1.");
            }
            return;
        case MaterialPropertyRange::Nonnegative:
            if (amount < 0.0F) {
                throw std::runtime_error("This material factor must be nonnegative.");
            }
            return;
        case MaterialPropertyRange::OpenSignedUnit:
            if (amount <= -1.0F || amount >= 1.0F) {
                throw std::runtime_error("Scatter anisotropy must be greater than -1 and less than 1.");
            }
            return;
        case MaterialPropertyRange::HairRoughness:
            if (amount < 0.01F || amount > 1.F) {
                throw std::invalid_argument("Hair roughness must be between 0.01 and 1.");
            }
            return;
        case MaterialPropertyRange::SubdivisionSteps:
            if (amount < 0 || amount > 6 || std::floor(amount) != amount) {
                throw std::invalid_argument("Displacement steps must be a whole number between 0 and 6.");
            }
            return;
        case MaterialPropertyRange::HairCuticleTilt:
            if (amount < -90.F || amount > 90.F) {
                throw std::invalid_argument("Hair cuticle tilt must be between -90 and 90 degrees.");
            }
            return;
        case MaterialPropertyRange::UnitInterval:
            if (amount < 0.0F || amount > 1.0F) {
                throw std::runtime_error("This material factor must be between 0 and 1.");
            }
    }
}

void validate(XMFLOAT3 color, MaterialProperty const property) {
    bool const allow_hdr = material_property_metadata(property).range == MaterialPropertyRange::Nonnegative;
    for (float const channel : {color.x, color.y, color.z}) {
        if (!std::isfinite(channel) || channel < 0.0F || (!allow_hdr && channel > 1.0F)) {
            throw std::runtime_error(allow_hdr ? "Material color channels must be finite and nonnegative."
                                               : "Material color channels must be between 0 and 1.");
        }
    }
}

void validate(bool, MaterialProperty) {}

float material_number(MaterialPropertyMetadata const& metadata, std::string_view const value) {
    return metadata.unit == MaterialPropertyUnit::Meters ? scene::parse_distance_meters(value) : scene::parse_finite_number(value);
}

DirectX::XMFLOAT3 color(std::string_view value) {
    auto const first = value.find(',');
    auto const second = first == std::string_view::npos ? std::string_view::npos : value.find(',', first + 1U);
    if (second == std::string_view::npos || value.find(',', second + 1U) != std::string_view::npos) {
        throw std::invalid_argument("Enter three linear RGB channels separated by commas.");
    }
    return {scene::parse_finite_number(value.substr(0U, first)), scene::parse_finite_number(value.substr(first + 1U, second - first - 1U)),
            scene::parse_finite_number(value.substr(second + 1U))};
}
} // namespace

void validate_material_parameters(SurfaceMaterial const& material) {
    if (material.medium_inside_density) {
        validate_density_field(*material.medium_inside_density);
    }
    if (material.medium_outside_density) {
        validate_density_field(*material.medium_outside_density);
    }
    auto const finite_sum = [](XMFLOAT3 a, XMFLOAT3 b) {
        return std::isfinite(a.x + b.x) && std::isfinite(a.y + b.y) && std::isfinite(a.z + b.z);
    };
    if (!finite_sum(material.medium_inside_absorption, material.medium_inside_scattering) ||
        !finite_sum(material.medium_outside_absorption, material.medium_outside_scattering)) {
        throw std::invalid_argument("Absorption plus scattering must form finite medium extinction coefficients.");
    }
    if (material.hair && !(material.index_of_refraction >= 1.F && material.index_of_refraction <= 3.F)) {
        throw std::invalid_argument("Hair index of refraction must be between 1 and 3.");
    }
}

MaterialValue parse_material_parameter(MaterialProperty const property, std::string_view const value) {
    switch (auto const& metadata = material_property_metadata(property); metadata.kind) {
        case MaterialPropertyKind::Number:
            return material_number(metadata, value);
        case MaterialPropertyKind::Color:
            return color(value);
        case MaterialPropertyKind::Toggle:
            if (value != "true" && value != "false") {
                throw std::invalid_argument("Enter true or false for this property.");
            }
            return value == "true";
        case MaterialPropertyKind::Texture:
            throw std::invalid_argument("Select a texture binding for this property.");
    }
    throw std::invalid_argument("Unknown material property type.");
}

MaterialValue material_property_value(SurfaceMaterial const& material, MaterialProperty const property) {
    return std::visit(
        [&](auto member) -> MaterialValue {
            using Type = std::decay_t<decltype(material.*member)>;
            if constexpr (std::is_same_v<Type, TextureBinding>) {
                throw std::invalid_argument("Use the material texture API for texture slots.");
            } else {
                return material.*member;
            }
        },
        members.at(index(property)));
}

bool material_detail::set_value(SurfaceMaterial& material, MaterialProperty property, MaterialValue const& value) {
    return std::visit(
        [&](auto member) -> bool {
            using Type = std::decay_t<decltype(material.*member)>;
            if constexpr (!std::is_same_v<Type, TextureBinding>) {
                if (auto const* typed = std::get_if<Type>(&value)) {
                    validate(*typed, property);
                    bool const changed = !equal(material.*member, *typed);
                    material.*member = *typed;
                    return changed;
                }
            }
            throw std::invalid_argument("The value does not match the material property's type.");
        },
        members.at(index(property)));
}

TextureBinding const& material_texture(SurfaceMaterial const& material, MaterialProperty const property) {
    return material.*texture_member(property);
}

void material_detail::set_texture_binding(SurfaceMaterial& material, MaterialProperty const property, TextureBinding binding) {
    material.*texture_member(property) = std::move(binding);
}

void validate_texture_mapping(MeshAsset const& mesh, MaterialProperty const property, unsigned const texcoord,
                              TextureAddress const address_u, TextureAddress const address_v) {
    if (mesh.shading != MeshShading::Surface &&
        (property == MaterialProperty::NormalTexture || property == MaterialProperty::CoatNormalTexture ||
         property == MaterialProperty::BumpTexture)) {
        return;
    }
    if (texcoord > 1U || (mesh.texcoord_mask & (1U << texcoord)) == 0U) {
        throw std::runtime_error(
            std::format("{} requires UV{}, which this mesh does not contain.", material_property_metadata(property).name, texcoord));
    }
    if (property == MaterialProperty::NormalTexture && texcoord != mesh.tangent_texcoord) {
        throw std::runtime_error(
            std::format("Normal map uses UV{} but mesh tangents were generated for UV{}.", texcoord, mesh.tangent_texcoord));
    }
    if (address_u > TextureAddress::Mirror || address_v > TextureAddress::Mirror) {
        throw std::runtime_error("A texture address mode must be repeat, clamp, or mirror.");
    }
}

void validate_material_geometry(assets::MeshAsset const& mesh, SurfaceMaterial const& material) {
    if (auto const& m = material.metallic_texture; m.image)
        validate_texture_mapping(mesh, MaterialProperty::MetallicRoughnessTexture, m.texcoord, m.address_u, m.address_v);
    for (std::size_t slot = first_texture; slot < first_texture + material_texture_count; ++slot) {
        auto const  property = static_cast<MaterialProperty>(slot);
        auto const& binding = material.*texture_member(property);
        if (binding.image) {
            validate_texture_mapping(mesh, property, binding.texcoord, binding.address_u, binding.address_v);
        }
    }
}
} // namespace tajs::assets
