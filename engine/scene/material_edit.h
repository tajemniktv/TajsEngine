#pragma once

#include "engine/assets/mesh_asset.h"
#include "engine/assets/surface_material.h"
#include "engine/scene/material_properties.h"

namespace tajs::scene
    {
    MaterialValue                  material_property_value(assets::SurfaceMaterial const & material, MaterialProperty property);
    assets::TextureBinding const & material_texture(assets::SurfaceMaterial const & material, MaterialProperty property);
    } // namespace tajs::scene

namespace tajs::scene::material_detail
    {
    constexpr std::size_t index(MaterialProperty property)
        {
        return static_cast <std::size_t>(property);
        }

    constexpr bool is_texture(MaterialProperty const property)
        {
        return index(property) < material_properties . size() &&
               material_property_metadata(property) . kind == MaterialPropertyKind::Texture;
        }

    bool set_value(assets::SurfaceMaterial & material, MaterialProperty property, MaterialValue const & value);
    void set_texture_binding(assets::SurfaceMaterial & material, MaterialProperty property, assets::TextureBinding binding);
    } // namespace tajs::scene::material_detail

namespace tajs::scene
    {
    void validate_material_geometry(assets::MeshAsset const & mesh, assets::SurfaceMaterial const & material);
    } // namespace tajs::scene
