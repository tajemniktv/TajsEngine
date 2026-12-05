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
        const wchar_t *       label;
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
                MaterialPropertyMetadata{"color", L"Base color", Color},
                MaterialPropertyMetadata{"roughness", L"Roughness"},
                MaterialPropertyMetadata{"metallic", L"Metallic"},
                MaterialPropertyMetadata{"emission", L"Emission", Color, Luminance, Nonnegative},
                MaterialPropertyMetadata{"opacity", L"Mask opacity"},
                MaterialPropertyMetadata{"alpha_cutoff", L"Mask cutoff (0 off)", Number, None, Nonnegative},
                MaterialPropertyMetadata{"normal_scale", L"Normal map scale", Number, None, Finite},
                MaterialPropertyMetadata{"occlusion_strength", L"Occlusion weight"},
                MaterialPropertyMetadata{"double_sided", L"Double-sided", Toggle, None, NotNumeric},
                MaterialPropertyMetadata{"ior", L"Index of refraction", Number, None, IndexOfRefraction},
                MaterialPropertyMetadata{"specular", L"Specular strength"},
                MaterialPropertyMetadata{"specular_color", L"Specular color", Color, None, Nonnegative},
                MaterialPropertyMetadata{"coat", L"Coat strength"},
                MaterialPropertyMetadata{"coat_roughness", L"Coat roughness"},
                MaterialPropertyMetadata{"coat_normal_scale", L"Coat normal scale", Number, None, Finite},
                MaterialPropertyMetadata{"sheen_color", L"Sheen color", Color},
                MaterialPropertyMetadata{"sheen_roughness", L"Sheen roughness"},
                MaterialPropertyMetadata{"transmission", L"Transmission"},
                MaterialPropertyMetadata{"thickness_m", L"Thickness", Number, Meters, Nonnegative},
                MaterialPropertyMetadata{"attenuation_color", L"Attenuation color", Color},
                MaterialPropertyMetadata{"attenuation_distance_m", L"Attenuation distance", Number, Meters, Nonnegative},
                MaterialPropertyMetadata{"diffuse_transmission", L"Diffuse transmission"},
                MaterialPropertyMetadata{"diffuse_transmission_color", L"Diffuse transmission color", Color},
                MaterialPropertyMetadata{"dispersion", L"Dispersion", Number, None, Nonnegative},
                MaterialPropertyMetadata{"unlit", L"Unlit", Toggle, None, NotNumeric},
                MaterialPropertyMetadata{"base_color_texture", L"Base color map", Texture, None, NotNumeric},
                MaterialPropertyMetadata{"metallic_roughness_texture", L"Metallic / roughness map", Texture, None, NotNumeric},
                MaterialPropertyMetadata{"normal_texture", L"Normal map", Texture, None, NotNumeric},
                MaterialPropertyMetadata{"occlusion_texture", L"Occlusion map", Texture, None, NotNumeric},
                MaterialPropertyMetadata{"emissive_texture", L"Emission map", Texture, None, NotNumeric},
                MaterialPropertyMetadata{"specular_texture", L"Specular strength map", Texture, None, NotNumeric},
                MaterialPropertyMetadata{"specular_color_texture", L"Specular color map", Texture, None, NotNumeric},
                MaterialPropertyMetadata{"coat_texture", L"Coat strength map", Texture, None, NotNumeric},
                MaterialPropertyMetadata{"coat_roughness_texture", L"Coat roughness map", Texture, None, NotNumeric},
                MaterialPropertyMetadata{"coat_normal_texture", L"Coat normal map", Texture, None, NotNumeric},
                MaterialPropertyMetadata{"sheen_color_texture", L"Sheen color map", Texture, None, NotNumeric},
                MaterialPropertyMetadata{"sheen_roughness_texture", L"Sheen roughness map", Texture, None, NotNumeric},
                MaterialPropertyMetadata{"transmission_texture", L"Transmission map", Texture, None, NotNumeric},
                MaterialPropertyMetadata{"thickness_texture", L"Thickness map", Texture, None, NotNumeric},
                MaterialPropertyMetadata{"diffuse_transmission_texture", L"Diffuse transmission map", Texture, None, NotNumeric},
                MaterialPropertyMetadata{
                "diffuse_transmission_color_texture",
                L"Diffuse transmission color map",
                Texture,
                None,
                NotNumeric
                },
                };
        }();
    static_assert(material_properties . size() == material_property_count);

    constexpr const MaterialPropertyMetadata & material_property_metadata(MaterialProperty property)
        {
        return material_properties . at(static_cast <std::size_t>(property));
        }
    } // namespace tajs::scene
