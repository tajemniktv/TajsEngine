#include "engine/scene/material_edit.h"

#include <cmath>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace tajs::scene
    {
    namespace
        {
        using assets::SurfaceMaterial;
        using assets::TextureAddress;
        using assets::TextureBinding;
        using DirectX::XMFLOAT3;
        using namespace material_detail;

        constexpr auto first_texture = index(MaterialProperty::BaseColorTexture);
        using Member                 = std::variant <XMFLOAT3 SurfaceMaterial::*, float SurfaceMaterial::*, bool SurfaceMaterial::*,
                                                     TextureBinding SurfaceMaterial::*>;
        constexpr std::array <Member, material_property_count> members{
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
                };

        template <typename T> bool equal(T const & left, T const & right)
            {
            return left == right;
            }

        bool equal(XMFLOAT3 left, XMFLOAT3 right)
            {
            return left . x == right . x && left . y == right . y && left . z == right . z;
            }

        TextureBinding SurfaceMaterial::* texture_member(MaterialProperty const property)
            {
            if (!is_texture(property))
                {
                throw std::invalid_argument("Expected a material texture slot.");
                }
            return std::get < TextureBinding
            SurfaceMaterial:: * > (members[index(property)]);
            }

        void validate(float const amount, MaterialProperty const property)
            {
            if (!std::isfinite(amount))
                {
                throw std::runtime_error("Enter a finite material value.");
                }
            switch (material_property_metadata(property) . range)
                {
                case MaterialPropertyRange::Finite:
                case MaterialPropertyRange::NotNumeric:
                    return;
                case MaterialPropertyRange::IndexOfRefraction:
                    if (amount != 0.0F && amount < 1.0F)
                        {
                        throw std::runtime_error("Index of refraction must be at least 1, or 0 for the glTF compatibility mode.");
                        }
                    return;
                case MaterialPropertyRange::Nonnegative:
                    if (amount < 0.0F)
                        {
                        throw std::runtime_error("This material factor must be nonnegative.");
                        }
                    return;
                case MaterialPropertyRange::UnitInterval:
                    if (amount < 0.0F || amount > 1.0F)
                        {
                        throw std::runtime_error("This material factor must be between 0 and 1.");
                        }
                }
            }

        void validate(XMFLOAT3 color, MaterialProperty const property)
            {
            bool const allow_hdr = material_property_metadata(property) . range == MaterialPropertyRange::Nonnegative;
            for (float const channel : {color . x, color . y, color . z})
                {
                if (!std::isfinite(channel) || channel < 0.0F || (!allow_hdr && channel > 1.0F))
                    {
                    throw std::runtime_error(
                                             allow_hdr ?
                                                 "Material color channels must be finite and nonnegative." :
                                                 "Material color channels must be between 0 and 1."
                                            );
                    }
                }
            }

        void validate(bool, MaterialProperty) {}

        void validate_texture(assets::MeshAsset const & mesh, MaterialProperty const property, TextureBinding const & binding)
            {
            if (!binding . image)
                {
                return;
                }
            auto const texcoords = mesh . texcoord_mask;
            if (auto const tangent_uv = mesh . tangent_texcoord;
                binding . texcoord > 1U || (texcoords & (1U << binding . texcoord)) == 0U ||
                (property == MaterialProperty::NormalTexture && binding . texcoord != tangent_uv))
                {
                throw std::runtime_error("This mesh has no compatible UV or tangent channel for the selected texture.");
                }
            if (binding . address_u > TextureAddress::Mirror || binding . address_v > TextureAddress::Mirror)
                {
                throw std::runtime_error("A texture address mode must be repeat, clamp, or mirror.");
                }
            }
        } // namespace

    MaterialValue material_property_value(SurfaceMaterial const & material, MaterialProperty const property)
        {
        return std::visit(
                          [&](auto member) -> MaterialValue
                              {
                              using Type = std::decay_t <decltype(material .* member)>;
                              if constexpr (std::is_same_v <Type, TextureBinding>)
                                  {
                                  throw std::invalid_argument("Use the material texture API for texture slots.");
                                  }
                              else
                                  {
                                  return material .* member;
                                  }
                              },
                          members . at(index(property))
                         );
        }

    bool material_detail::set_value(SurfaceMaterial & material, MaterialProperty property, MaterialValue const & value)
        {
        return std::visit(
                          [&](auto member) -> bool
                              {
                              using Type = std::decay_t <decltype(material .* member)>;
                              if constexpr (!std::is_same_v <Type, TextureBinding>)
                                  {
                                  if (auto const * typed = std::get_if <Type>(&value))
                                      {
                                      validate(*typed, property);
                                      bool const changed = !equal(material .* member, *typed);
                                      material .* member = *typed;
                                      return changed;
                                      }
                                  }
                              throw std::invalid_argument("The value does not match the material property's type.");
                              },
                          members . at(index(property))
                         );
        }

    TextureBinding const & material_texture(SurfaceMaterial const & material, MaterialProperty const property)
        {
        return material .* texture_member(property);
        }

    void material_detail::set_texture_binding(SurfaceMaterial & material, MaterialProperty const property, TextureBinding binding)
        {
        material .* texture_member(property) = std::move(binding);
        }

    void validate_material_geometry(assets::MeshAsset const & mesh, SurfaceMaterial const & material)
        {
        for (std::size_t slot = first_texture; slot < members . size(); ++slot)
            {
            auto const property = static_cast <MaterialProperty>(slot);
            validate_texture(mesh, property, material .* texture_member(property));
            }
        }
    } // namespace tajs::scene
