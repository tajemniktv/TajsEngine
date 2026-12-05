#pragma once

#include "engine/scene/material_properties.h"

namespace tajs::scene {

MaterialValue material_property_value(const assets::SurfaceMaterial &material, MaterialProperty property);
const assets::TextureBinding &material_texture(const assets::SurfaceMaterial &material, MaterialProperty property);

} // namespace tajs::scene

namespace tajs::scene::material_detail {

constexpr std::size_t index(MaterialProperty property) {
    return static_cast<std::size_t>(property);
}

constexpr bool is_texture(MaterialProperty property) {
    return index(property) < material_properties.size() &&
           material_property_metadata(property).kind == MaterialPropertyKind::Texture;
}

bool set_value(SceneObject &object, MaterialProperty property, const MaterialValue &value);
bool set_value(assets::SurfaceMaterial &material, MaterialProperty property, const MaterialValue &value);
void set_texture_binding(assets::SurfaceMaterial &material, MaterialProperty property, assets::TextureBinding binding);
std::shared_ptr<const assets::ImageAsset> load_image(const std::filesystem::path &path);
bool set_texture(SceneObject &object, MaterialProperty property, std::filesystem::path source,
                 assets::TextureBinding binding);

} // namespace tajs::scene::material_detail

namespace tajs::scene {

assets::SurfaceMaterial resolve_native_material(const SceneObject &object, const ResolvedPrimitive &primitive);
void validate_native_material_geometry(const SceneObject &object, const ResolvedPrimitive &primitive);

} // namespace tajs::scene
