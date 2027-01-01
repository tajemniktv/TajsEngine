#pragma once

#include "engine/assets/material_property_types.h"

#include <array>

#include <string_view>

namespace tajs::assets {
enum class MaterialPropertyKind { Number, Color, Toggle, Texture };

enum class MaterialPropertyUnit { None, Meters, Luminance, InverseMeters, InverseStrandRadii, Degrees };

enum class MaterialPropertyRange {
    UnitInterval,
    Nonnegative,
    Finite,
    IndexOfRefraction,
    FilmIndexOfRefraction,
    OpenSignedUnit,
    HairRoughness,
    HairCuticleTilt,
    SubdivisionSteps,
    NotNumeric
};

struct MaterialPropertyMetadata {
    std::string_view      name;
    wchar_t const*        label;
    MaterialPropertyKind  kind = MaterialPropertyKind::Number;
    MaterialPropertyUnit  unit = MaterialPropertyUnit::None;
    MaterialPropertyRange range = MaterialPropertyRange::UnitInterval;
};

inline constexpr auto material_properties = [] {
    using enum MaterialPropertyKind;
    using enum MaterialPropertyUnit;
    using enum MaterialPropertyRange;
    return std::array{
        MaterialPropertyMetadata{.name = "color", .label = L"Base color", .kind = Color},
        MaterialPropertyMetadata{.name = "roughness", .label = L"Roughness"},
        MaterialPropertyMetadata{.name = "metallic", .label = L"Metallic"},
        MaterialPropertyMetadata{.name = "emission", .label = L"Emission", .kind = Color, .unit = Luminance, .range = Nonnegative},
        MaterialPropertyMetadata{.name = "opacity", .label = L"Opacity"},
        MaterialPropertyMetadata{
            .name = "alpha_cutoff", .label = L"Mask cutoff (0 off)", .kind = Number, .unit = None, .range = Nonnegative},
        MaterialPropertyMetadata{.name = "normal_scale", .label = L"Normal map scale", .kind = Number, .unit = None, .range = Finite},
        MaterialPropertyMetadata{.name = "occlusion_strength", .label = L"Occlusion weight"},
        MaterialPropertyMetadata{.name = "double_sided", .label = L"Double-sided", .kind = Toggle, .unit = None, .range = NotNumeric},
        MaterialPropertyMetadata{.name = "ior", .label = L"Index of refraction", .kind = Number, .unit = None, .range = IndexOfRefraction},
        MaterialPropertyMetadata{.name = "specular", .label = L"Specular strength"},
        MaterialPropertyMetadata{.name = "specular_color", .label = L"Specular color", .kind = Color, .unit = None, .range = Nonnegative},
        MaterialPropertyMetadata{.name = "coat", .label = L"Coat strength"},
        MaterialPropertyMetadata{.name = "coat_roughness", .label = L"Coat roughness"},
        MaterialPropertyMetadata{.name = "coat_normal_scale", .label = L"Coat normal scale", .kind = Number, .unit = None, .range = Finite},
        MaterialPropertyMetadata{.name = "sheen_color", .label = L"Sheen color", .kind = Color},
        MaterialPropertyMetadata{.name = "sheen_roughness", .label = L"Sheen roughness"},
        MaterialPropertyMetadata{.name = "transmission", .label = L"Transmission"},
        MaterialPropertyMetadata{.name = "thickness_m", .label = L"Thickness", .kind = Number, .unit = Meters, .range = Nonnegative},
        MaterialPropertyMetadata{.name = "attenuation_color", .label = L"Attenuation color", .kind = Color},
        MaterialPropertyMetadata{
            .name = "attenuation_distance_m", .label = L"Attenuation distance", .kind = Number, .unit = Meters, .range = Nonnegative},
        MaterialPropertyMetadata{.name = "diffuse_transmission", .label = L"Diffuse transmission"},
        MaterialPropertyMetadata{.name = "diffuse_transmission_color", .label = L"Diffuse transmission color", .kind = Color},
        MaterialPropertyMetadata{.name = "dispersion", .label = L"Dispersion", .kind = Number, .unit = None, .range = Nonnegative},
        MaterialPropertyMetadata{.name = "unlit", .label = L"Unlit", .kind = Toggle, .unit = None, .range = NotNumeric},
        MaterialPropertyMetadata{.name = "alpha_blend", .label = L"Alpha blending", .kind = Toggle, .unit = None, .range = NotNumeric},
        MaterialPropertyMetadata{
            .name = "emission_strength", .label = L"Emission strength", .kind = Number, .unit = None, .range = Nonnegative},
        MaterialPropertyMetadata{.name = "iridescence", .label = L"Iridescence"},
        MaterialPropertyMetadata{
            .name = "iridescence_ior", .label = L"Film IOR", .kind = Number, .unit = None, .range = FilmIndexOfRefraction},
        MaterialPropertyMetadata{.name = "iridescence_thickness_min_nm",
                                 .label = L"Film thickness at black (nm)",
                                 .kind = Number,
                                 .unit = None,
                                 .range = Nonnegative},
        MaterialPropertyMetadata{.name = "iridescence_thickness_max_nm",
                                 .label = L"Film thickness at white (nm)",
                                 .kind = Number,
                                 .unit = None,
                                 .range = Nonnegative},
        MaterialPropertyMetadata{.name = "anisotropy", .label = L"Anisotropy"},
        MaterialPropertyMetadata{
            .name = "anisotropy_rotation", .label = L"Anisotropy rotation (rad)", .kind = Number, .unit = None, .range = Finite},
        MaterialPropertyMetadata{
            .name = "specular_glossiness", .label = L"Specular / glossiness", .kind = Toggle, .unit = None, .range = NotNumeric},
        MaterialPropertyMetadata{.name = "glossiness", .label = L"Glossiness"},
        MaterialPropertyMetadata{.name = "retroreflection", .label = L"Retroreflection"},
        MaterialPropertyMetadata{.name = "scatter", .label = L"Scatter strength"},
        MaterialPropertyMetadata{.name = "multiscatter_color", .label = L"Scatter color", .kind = Color},
        MaterialPropertyMetadata{
            .name = "scatter_anisotropy", .label = L"Scatter anisotropy", .kind = Number, .unit = None, .range = OpenSignedUnit},
        MaterialPropertyMetadata{
            .name = "base_color_texture", .label = L"Base color map", .kind = Texture, .unit = None, .range = NotNumeric},
        MaterialPropertyMetadata{
            .name = "metallic_roughness_texture", .label = L"Metallic / roughness map", .kind = Texture, .unit = None, .range = NotNumeric},
        MaterialPropertyMetadata{.name = "normal_texture", .label = L"Normal map", .kind = Texture, .unit = None, .range = NotNumeric},
        MaterialPropertyMetadata{
            .name = "occlusion_texture", .label = L"Occlusion map", .kind = Texture, .unit = None, .range = NotNumeric},
        MaterialPropertyMetadata{.name = "emissive_texture", .label = L"Emission map", .kind = Texture, .unit = None, .range = NotNumeric},
        MaterialPropertyMetadata{
            .name = "specular_texture", .label = L"Specular strength map", .kind = Texture, .unit = None, .range = NotNumeric},
        MaterialPropertyMetadata{
            .name = "specular_color_texture", .label = L"Specular color map", .kind = Texture, .unit = None, .range = NotNumeric},
        MaterialPropertyMetadata{.name = "coat_texture", .label = L"Coat strength map", .kind = Texture, .unit = None, .range = NotNumeric},
        MaterialPropertyMetadata{
            .name = "coat_roughness_texture", .label = L"Coat roughness map", .kind = Texture, .unit = None, .range = NotNumeric},
        MaterialPropertyMetadata{
            .name = "coat_normal_texture", .label = L"Coat normal map", .kind = Texture, .unit = None, .range = NotNumeric},
        MaterialPropertyMetadata{
            .name = "sheen_color_texture", .label = L"Sheen color map", .kind = Texture, .unit = None, .range = NotNumeric},
        MaterialPropertyMetadata{
            .name = "sheen_roughness_texture", .label = L"Sheen roughness map", .kind = Texture, .unit = None, .range = NotNumeric},
        MaterialPropertyMetadata{
            .name = "transmission_texture", .label = L"Transmission map", .kind = Texture, .unit = None, .range = NotNumeric},
        MaterialPropertyMetadata{
            .name = "thickness_texture", .label = L"Thickness map", .kind = Texture, .unit = None, .range = NotNumeric},
        MaterialPropertyMetadata{.name = "diffuse_transmission_texture",
                                 .label = L"Diffuse transmission map",
                                 .kind = Texture,
                                 .unit = None,
                                 .range = NotNumeric},
        MaterialPropertyMetadata{.name = "diffuse_transmission_color_texture",
                                 .label = L"Diffuse transmission color map",
                                 .kind = Texture,
                                 .unit = None,
                                 .range = NotNumeric},
        MaterialPropertyMetadata{
            .name = "iridescence_texture", .label = L"Iridescence map", .kind = Texture, .unit = None, .range = NotNumeric},
        MaterialPropertyMetadata{
            .name = "iridescence_thickness_texture", .label = L"Film thickness map", .kind = Texture, .unit = None, .range = NotNumeric},
        MaterialPropertyMetadata{
            .name = "anisotropy_texture", .label = L"Anisotropy map", .kind = Texture, .unit = None, .range = NotNumeric},
        MaterialPropertyMetadata{.name = "specular_glossiness_texture",
                                 .label = L"Specular / glossiness map",
                                 .kind = Texture,
                                 .unit = None,
                                 .range = NotNumeric},
        MaterialPropertyMetadata{
            .name = "retroreflection_texture", .label = L"Retroreflection map", .kind = Texture, .unit = None, .range = NotNumeric},
        MaterialPropertyMetadata{
            .name = "scatter_texture", .label = L"Scatter strength map", .kind = Texture, .unit = None, .range = NotNumeric},
        MaterialPropertyMetadata{
            .name = "multiscatter_color_texture", .label = L"Scatter color map", .kind = Texture, .unit = None, .range = NotNumeric},
        MaterialPropertyMetadata{.name = "bump_texture", .label = L"Height map", .kind = Texture, .unit = None, .range = NotNumeric},
        MaterialPropertyMetadata{.name = "bump_scale_m", .label = L"Bump height", .kind = Number, .unit = Meters, .range = Finite},
        MaterialPropertyMetadata{
            .name = "interface_ior", .label = L"Relative IOR · 0 = automatic", .kind = Number, .unit = None, .range = Nonnegative},
        MaterialPropertyMetadata{
            .name = "interface_thin", .label = L"Thin optical interface", .kind = Toggle, .unit = None, .range = NotNumeric},
        MaterialPropertyMetadata{
            .name = "null_interface", .label = L"Invisible medium boundary", .kind = Toggle, .unit = None, .range = NotNumeric},
        MaterialPropertyMetadata{
            .name = "medium_interface", .label = L"Explicit boundary media", .kind = Toggle, .unit = None, .range = NotNumeric},
        MaterialPropertyMetadata{
            .name = "medium_inside_absorption", .label = L"Inside absorption", .kind = Color, .unit = InverseMeters, .range = Nonnegative},
        MaterialPropertyMetadata{
            .name = "medium_inside_scattering", .label = L"Inside scattering", .kind = Color, .unit = InverseMeters, .range = Nonnegative},
        MaterialPropertyMetadata{
            .name = "medium_inside_anisotropy", .label = L"Inside anisotropy", .kind = Number, .unit = None, .range = OpenSignedUnit},
        MaterialPropertyMetadata{.name = "medium_outside_absorption",
                                 .label = L"Outside absorption",
                                 .kind = Color,
                                 .unit = InverseMeters,
                                 .range = Nonnegative},
        MaterialPropertyMetadata{.name = "medium_outside_scattering",
                                 .label = L"Outside scattering",
                                 .kind = Color,
                                 .unit = InverseMeters,
                                 .range = Nonnegative},
        MaterialPropertyMetadata{
            .name = "medium_outside_anisotropy", .label = L"Outside anisotropy", .kind = Number, .unit = None, .range = OpenSignedUnit},
        MaterialPropertyMetadata{.name = "hair", .label = L"Hair", .kind = Toggle, .unit = None, .range = NotNumeric},
        MaterialPropertyMetadata{
            .name = "hair_absorption", .label = L"Absorption (RGB)", .kind = Color, .unit = InverseStrandRadii, .range = Nonnegative},
        MaterialPropertyMetadata{.name = "hair_beta_m", .label = L"Longitudinal roughness", .range = HairRoughness},
        MaterialPropertyMetadata{.name = "hair_beta_n", .label = L"Azimuthal roughness", .range = HairRoughness},
        MaterialPropertyMetadata{.name = "hair_alpha_degrees", .label = L"Cuticle tilt", .unit = Degrees, .range = HairCuticleTilt},
        MaterialPropertyMetadata{.name = "displacement_steps", .label = L"Displacement steps", .range = SubdivisionSteps},
        MaterialPropertyMetadata{.name = "recessed_displacement", .label = L"Recessed displacement", .kind = Toggle, .range = NotNumeric},
    };
}();
static_assert(material_properties.size() == material_property_count);

constexpr MaterialPropertyMetadata const& material_property_metadata(MaterialProperty property) {
    return material_properties.at(static_cast<std::size_t>(property));
}
} // namespace tajs::assets
