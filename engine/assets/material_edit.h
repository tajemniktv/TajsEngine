#pragma once

#include "engine/assets/mesh_asset.h"
#include "engine/assets/surface_material.h"
#include "engine/assets/material_properties.h"

namespace tajs::assets {
MaterialValue parse_material_parameter(MaterialProperty property, std::string_view value);
MaterialValue material_property_value(assets::SurfaceMaterial const& material, MaterialProperty property);
assets::TextureBinding const& material_texture(assets::SurfaceMaterial const& material, MaterialProperty property);
void validate_material_parameters(assets::SurfaceMaterial const& material);
} // namespace tajs::assets

namespace tajs::assets::material_detail {
constexpr std::size_t index(MaterialProperty property) { return static_cast<std::size_t>(property); }

constexpr bool is_texture(MaterialProperty const property) {
    return index(property) < material_properties.size() && material_property_metadata(property).kind == MaterialPropertyKind::Texture;
}

bool set_value(assets::SurfaceMaterial& material, MaterialProperty property, MaterialValue const& value);
void set_texture_binding(assets::SurfaceMaterial& material, MaterialProperty property, assets::TextureBinding binding);
} // namespace tajs::assets::material_detail

namespace tajs::assets {
void validate_texture_mapping(MeshAsset const& mesh, MaterialProperty property, unsigned texcoord, TextureAddress address_u,
                              TextureAddress address_v);
void validate_material_geometry(assets::MeshAsset const& mesh, assets::SurfaceMaterial const& material);
} // namespace tajs::assets
