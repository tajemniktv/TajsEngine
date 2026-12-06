#pragma once

#include "engine/scene/material_property_types.h"

#include <array>

#include <string_view>

namespace tajs::scene
    {
    enum class MaterialPropertyKind { Number, Color, Toggle, Texture };

    enum class MaterialPropertyUnit { None, Meters, Luminance };

    enum class MaterialPropertyRange { UnitInterval, Nonnegative, Finite, IndexOfRefraction, NotNumeric };

    struct MaterialPropertyMetadata
        {
        std::string_view      name;
        wchar_t const *       label;
        MaterialPropertyKind  kind  = MaterialPropertyKind::Number;
        MaterialPropertyUnit  unit  = MaterialPropertyUnit::None;
        MaterialPropertyRange range = MaterialPropertyRange::UnitInterval;
        };

    inline constexpr auto material_properties = []
        {
        using enum MaterialPropertyKind;
        using enum MaterialPropertyUnit;
        using enum MaterialPropertyRange;
        return std::array{
                MaterialPropertyMetadata{.name = "color", .label = L"Base color", .kind = Color},
                MaterialPropertyMetadata{.name = "roughness", .label = L"Roughness"},
                MaterialPropertyMetadata{.name = "metallic", .label = L"Metallic"},
                MaterialPropertyMetadata{.name = "emission", .label = L"Emission", .kind = Color, .unit = Luminance, .range = Nonnegative},
                MaterialPropertyMetadata{.name = "opacity", .label = L"Mask opacity"},
                MaterialPropertyMetadata{.name = "alpha_cutoff", .label = L"Mask cutoff (0 off)", .kind = Number, .unit = None, .range = Nonnegative},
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
                        .name = "attenuation_distance_m",
                        .label = L"Attenuation distance",
                        .kind = Number,
                        .unit = Meters,
                        .range = Nonnegative
                        },
                MaterialPropertyMetadata{.name = "diffuse_transmission", .label = L"Diffuse transmission"},
                MaterialPropertyMetadata{.name = "diffuse_transmission_color", .label = L"Diffuse transmission color", .kind = Color},
                MaterialPropertyMetadata{.name = "dispersion", .label = L"Dispersion", .kind = Number, .unit = None, .range = Nonnegative},
                MaterialPropertyMetadata{.name = "unlit", .label = L"Unlit", .kind = Toggle, .unit = None, .range = NotNumeric},
                MaterialPropertyMetadata{.name = "base_color_texture", .label = L"Base color map", .kind = Texture, .unit = None, .range = NotNumeric},
                MaterialPropertyMetadata{
                        .name = "metallic_roughness_texture",
                        .label = L"Metallic / roughness map",
                        .kind = Texture,
                        .unit = None,
                        .range = NotNumeric
                        },
                MaterialPropertyMetadata{.name = "normal_texture", .label = L"Normal map", .kind = Texture, .unit = None, .range = NotNumeric},
                MaterialPropertyMetadata{.name = "occlusion_texture", .label = L"Occlusion map", .kind = Texture, .unit = None, .range = NotNumeric},
                MaterialPropertyMetadata{.name = "emissive_texture", .label = L"Emission map", .kind = Texture, .unit = None, .range = NotNumeric},
                MaterialPropertyMetadata{.name = "specular_texture", .label = L"Specular strength map", .kind = Texture, .unit = None, .range = NotNumeric},
                MaterialPropertyMetadata{.name = "specular_color_texture", .label = L"Specular color map", .kind = Texture, .unit = None, .range = NotNumeric},
                MaterialPropertyMetadata{.name = "coat_texture", .label = L"Coat strength map", .kind = Texture, .unit = None, .range = NotNumeric},
                MaterialPropertyMetadata{.name = "coat_roughness_texture", .label = L"Coat roughness map", .kind = Texture, .unit = None, .range = NotNumeric},
                MaterialPropertyMetadata{.name = "coat_normal_texture", .label = L"Coat normal map", .kind = Texture, .unit = None, .range = NotNumeric},
                MaterialPropertyMetadata{.name = "sheen_color_texture", .label = L"Sheen color map", .kind = Texture, .unit = None, .range = NotNumeric},
                MaterialPropertyMetadata{.name = "sheen_roughness_texture", .label = L"Sheen roughness map", .kind = Texture, .unit = None, .range = NotNumeric},
                MaterialPropertyMetadata{.name = "transmission_texture", .label = L"Transmission map", .kind = Texture, .unit = None, .range = NotNumeric},
                MaterialPropertyMetadata{.name = "thickness_texture", .label = L"Thickness map", .kind = Texture, .unit = None, .range = NotNumeric},
                MaterialPropertyMetadata{
                        .name = "diffuse_transmission_texture",
                        .label = L"Diffuse transmission map",
                        .kind = Texture,
                        .unit = None,
                        .range = NotNumeric
                        },
                MaterialPropertyMetadata{
                .name = "diffuse_transmission_color_texture",
                .label = L"Diffuse transmission color map",
                .kind = Texture,
                .unit = None,
                .range = NotNumeric
                },
                };
        }();
    static_assert(material_properties . size() == material_property_count);

    constexpr MaterialPropertyMetadata const & material_property_metadata(MaterialProperty property)
        {
        return material_properties . at(static_cast <std::size_t>(property));
        }
    } // namespace tajs::scene
