#pragma once

#include "engine/scene/document.h"

#include <string_view>

namespace tajs::scene::material_detail {

inline constexpr std::array<std::string_view, material_property_count> option_names{
    "color", "roughness", "metallic", "emission", "opacity", "alpha_cutoff", "normal_scale",
    "occlusion_strength", "double_sided", "base_color_texture", "metallic_roughness_texture", "normal_texture",
    "occlusion_texture", "emissive_texture",
};

constexpr std::size_t index(MaterialProperty property) {
    return static_cast<std::size_t>(property);
}

constexpr bool is_texture(MaterialProperty property) {
    return property >= MaterialProperty::BaseColorTexture && property < MaterialProperty::Count;
}

MaterialValue value(const SceneObject &object, MaterialProperty property);
bool set_value(SceneObject &object, MaterialProperty property, const MaterialValue &value);
std::shared_ptr<const assets::ImageAsset> load_image(const std::filesystem::path &path);
bool set_texture(SceneObject &object, MaterialProperty property, std::filesystem::path source,
                 assets::TextureBinding binding);

} // namespace tajs::scene::material_detail
