#pragma once

#include "engine/scene/material_properties.h"

namespace tajs::scene::material_detail {

constexpr std::size_t index(MaterialProperty property) {
    return static_cast<std::size_t>(property);
}

constexpr bool is_texture(MaterialProperty property) {
    return index(property) < material_properties.size() &&
           material_property_metadata(property).kind == MaterialPropertyKind::Texture;
}

bool set_value(SceneObject &object, MaterialProperty property, const MaterialValue &value);
std::shared_ptr<const assets::ImageAsset> load_image(const std::filesystem::path &path);
bool set_texture(SceneObject &object, MaterialProperty property, std::filesystem::path source,
                 assets::TextureBinding binding);

} // namespace tajs::scene::material_detail
