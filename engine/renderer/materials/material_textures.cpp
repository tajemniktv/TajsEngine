#include "engine/renderer/materials/material_textures.h"

#include "engine/assets/texture_product.h"
#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/descriptors/descriptor_heap.h"

#include <algorithm>
#include <array>
#include <format>
#include <stdexcept>

namespace tajs::renderer
    {
    namespace
        {
        using graphics::TextureColorSpace;

        struct MaterialBinding
            {
            constexpr MaterialBinding(
                    assets::TextureBinding assets::SurfaceMaterial::* binding,
                    TextureColorSpace const fallback,
                    bool const is_normal = false
                    )
                : member(binding), color_space(fallback), normal(is_normal)
                {}

            assets::TextureBinding assets::SurfaceMaterial::* member;
            TextureColorSpace                                  color_space;
            bool                                               normal;
            };

        constexpr std::array <MaterialBinding, 16U> material_bindings{{
                {&assets::SurfaceMaterial::base_color_texture, TextureColorSpace::Srgb},
                {&assets::SurfaceMaterial::metallic_roughness_texture, TextureColorSpace::Linear},
                {&assets::SurfaceMaterial::normal_texture, TextureColorSpace::Linear, true},
                {&assets::SurfaceMaterial::occlusion_texture, TextureColorSpace::Linear},
                {&assets::SurfaceMaterial::emissive_texture, TextureColorSpace::Srgb},
                {&assets::SurfaceMaterial::specular_texture, TextureColorSpace::Linear},
                {&assets::SurfaceMaterial::specular_color_texture, TextureColorSpace::Srgb},
                {&assets::SurfaceMaterial::coat_texture, TextureColorSpace::Linear},
                {&assets::SurfaceMaterial::coat_roughness_texture, TextureColorSpace::Linear},
                {&assets::SurfaceMaterial::coat_normal_texture, TextureColorSpace::Linear, true},
                {&assets::SurfaceMaterial::sheen_color_texture, TextureColorSpace::Srgb},
                {&assets::SurfaceMaterial::sheen_roughness_texture, TextureColorSpace::Linear},
                {&assets::SurfaceMaterial::transmission_texture, TextureColorSpace::Linear},
                {&assets::SurfaceMaterial::thickness_texture, TextureColorSpace::Linear},
                {&assets::SurfaceMaterial::diffuse_transmission_texture, TextureColorSpace::Linear},
                {&assets::SurfaceMaterial::diffuse_transmission_color_texture, TextureColorSpace::Srgb}
                }};

        void validate_sampler(assets::TextureBinding const & binding)
            {
            using assets::TextureAddress;
            if (binding . texcoord > 1U)
                {
                throw std::invalid_argument("A material texture binding requires texture coordinate set 0 or 1.");
                }
            if (binding . address_u < TextureAddress::Repeat || binding . address_u > TextureAddress::Mirror ||
                binding . address_v < TextureAddress::Repeat || binding . address_v > TextureAddress::Mirror)
                {
                throw std::invalid_argument("A material texture binding has an invalid address mode.");
                }
            }

        struct Request
            {
            std::shared_ptr <assets::ImageAsset const> image;
            MaterialTextures::Key                      key;
            };

        MaterialTextures::Key texture_key(assets::TextureBinding const & binding, TextureColorSpace const fallback)
            {
            auto const space = binding . color_space == assets::TextureColorSpace::Automatic ?
                                   fallback :
                                   binding . color_space == assets::TextureColorSpace::SRgb ?
                                       TextureColorSpace::Srgb :
                                       TextureColorSpace::Linear;
            return {.image = binding . image . get(), .color_space = space, .compression = binding . compression, .mipmaps = binding . generate_mips};
            }
        } // namespace

    std::size_t MaterialTextures::KeyHash::operator()(Key const & key) const noexcept
        {
        return std::hash <assets::ImageAsset const *>{}(key . image) ^
               (static_cast <std::size_t>(key . color_space) << 1) ^ (static_cast <std::size_t>(key . compression) << 2) ^
               (key . mipmaps ? 1U : 0U);
        }

    std::uint32_t MaterialTextures::Publication::binding(
            assets::TextureBinding const & binding,
            TextureColorSpace const        color_space
            ) const
        {
        if (binding . image == nullptr)
            {
            return 0U;
            }
        validate_sampler(binding);
        auto const slot  = slots . find(texture_key(binding, color_space));
        auto const index = slot == slots . end() ? 0U : slot -> second;
        if (index == 0U)
            {
            throw std::logic_error("A material references a texture outside the publication.");
            }
        auto const sampler   = 3U * static_cast <unsigned>(binding . address_u) + static_cast <unsigned>(binding . address_v);
        constexpr std::uint32_t normal_xy_flag = std::uint32_t{1U} << 21U;
        auto const normal_xy = binding . compression == assets::TextureCompression::BC5 ? normal_xy_flag : 0U;
        return index | (binding . texcoord << 16U) | (sampler << 17U) | normal_xy;
        }

    unsigned MaterialTextures::capacity_for(graphics::Device & device)
        {
        D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
        graphics::check(
                        device . native() . CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, graphics::d3d_uint <sizeof(options)>()),
                        "Read D3D12 resource binding tier"
                       );
        return options . ResourceBindingTier >= D3D12_RESOURCE_BINDING_TIER_2 ? extended_capacity : tier1_capacity;
        }

    graphics::SampledTexture const * MaterialTextures::sampled_image(assets::ImageAsset const & image) const
        {
        for (auto const & entry : current_ . entries)
            {
            if (entry . image . get() == &image && entry . texture . resource != nullptr)
                {
                return &entry . texture;
                }
            }
        return nullptr;
        }

    MaterialTextures::MaterialTextures(
            graphics::Device &               device,
            graphics::DescriptorHeap const & heap,
            unsigned const                   first_slot,
            unsigned const                   capacity
            )
        : device_(device),
          heap_(heap),
          first_slot_(first_slot),
          capacity_(capacity)
        {
        unsigned const initial_bindings = capacity == tier1_capacity ? capacity : 1U;
        for (unsigned index = 0U; index < initial_bindings; ++index)
            {
            write_descriptor(index, {});
            }
        }

    void MaterialTextures::validate_bindings(std::span <SceneInstance const> const instances)
        {
        for (auto const & instance : instances)
            {
            for (auto const & slot : material_bindings)
                {
                if (auto const & binding = instance . material .* slot . member; binding . image != nullptr)
                    {
                    validate_sampler(binding);
                    }
                }
            }
        }

    MaterialTextures::Publication MaterialTextures::prepare(std::span <SceneInstance const> const instances)
        {
        std::vector <Request> requests;
        Publication           publication;
        auto const            add = [&](assets::TextureBinding const & binding, TextureColorSpace const color_space, bool const normal)
            {
            if (binding . image == nullptr)
                {
                return;
                }
            auto const key = texture_key(binding, color_space);
            if (key . compression == assets::TextureCompression::BC5 && (!normal || key . color_space != TextureColorSpace::Linear))
                {
                throw std::invalid_argument("BC5 requires a linear normal-map binding.");
                }
            if (auto & requested_slot = publication . slots[key]; requested_slot == 0U)
                {
                if (requests . size() == capacity_ - 1U)
                    {
                    auto const message = std::format("This adapter supports {} material texture views per scene.", capacity_ - 1U);
                    throw std::length_error(message);
                    }
                requested_slot = capacity_;
                requests . push_back({.image = binding . image, .key = key});
                }
            };
        for (auto const & instance : instances)
            {
            for (auto const & slot : material_bindings)
                {
                add(instance . material .* slot . member, slot . color_space, slot . normal);
                }
            }

        publication . entries . resize(std::max(current_ . entries . size(), requests . size() + 1U));
        for (unsigned index = 1U; index < current_ . entries . size(); ++index)
            {
            auto const & old = current_ . entries[index];
            if (auto const match = publication . slots . find(old . key); match != publication . slots . end())
                {
                publication . entries[index] = old;
                match -> second              = index;
                }
            }

        std::vector <unsigned> new_slots;
        unsigned               free_slot = 1U;
        for (auto const & needed : requests)
            {
            auto & slot = publication . slots . at(needed . key);
            if (slot != capacity_)
                {
                continue;
                }
            while (publication . entries[free_slot] . image)
                {
                ++free_slot;
                }
            publication . entries[free_slot] = {.image = needed . image, .key = needed . key, .texture = {}};
            slot                             = free_slot;
            new_slots . push_back(free_slot++);
            }
        if (new_slots . empty())
            {
            return publication;
            }

        auto const                                          cache = assets::derived_data_options();
        std::vector <assets::TextureProduct>                products;
        std::vector <graphics::SampledTextureProductUpload> uploads;
        products . reserve(new_slots . size());
        uploads . reserve(new_slots . size());
        for (auto const slot : new_slots)
            {
            auto const & entry       = publication . entries[slot];
            auto const & key         = entry . key;
            auto const   color_space = key . color_space == TextureColorSpace::Srgb ?
                                         assets::TextureColorSpace::SRgb :
                                         assets::TextureColorSpace::Linear;
            products . push_back(
                                 assets::build_texture_product(
                                                               assets::decoded_texture(entry . image -> encoded, 0U, cache),
                                                               {.color_space = color_space, .compression = key . compression, .generate_mips = key . mipmaps},
                                                               cache
                                                              )
                                );
            uploads . push_back({.product = products . back(), .name = L"Scene material texture"});
            }
        auto textures = graphics::upload_sampled_texture_products(device_, uploads);
        for (std::size_t index = 0U; index < new_slots . size(); ++index)
            {
            publication . entries[new_slots[index]] . texture = std::move(textures[index]);
            }
        publication . uploads = static_cast <unsigned>(new_slots . size());
        return publication;
        }

    void MaterialTextures::write_descriptor(unsigned const index, Entry const & entry) const
        {
        auto const slot = heap_ . cpu(first_slot_ + index);
        if (entry . texture . resource != nullptr)
            {
            entry . texture . write_srv(device_ . native(), slot);
            return;
            }
        constexpr D3D12_SHADER_RESOURCE_VIEW_DESC view{
                .Format                  = DXGI_FORMAT_R8G8B8A8_UNORM,
                .ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D,
                .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
                .Texture2D               = {.MostDetailedMip = 0U, .MipLevels = 1U, .PlaneSlice = 0U, .ResourceMinLODClamp = 0.0F}
                };
        device_ . native() . CreateShaderResourceView(nullptr, &view, slot);
        }

    void MaterialTextures::retiring_resources(Publication const & publication, std::vector <ID3D12Resource *> & resources) const
        {
        for (unsigned index = 1U; index < current_ . entries . size(); ++index)
            {
            if (auto const previous = current_ . entries[index] . texture . resource . Get();
                previous != nullptr && previous != publication . entries[index] . texture . resource . Get())
                {
                resources . push_back(previous);
                }
            }
        }

    void MaterialTextures::publish(Publication publication)
        {
        for (unsigned index = 1U; index < publication . entries . size(); ++index)
            {
            auto const & entry = publication . entries[index];
            if (auto const previous = index < current_ . entries . size() ? current_ . entries[index] . texture . resource . Get() : nullptr;
                entry . texture . resource . Get() != previous)
                {
                write_descriptor(index, entry);
                }
            }
        while (publication . entries . size() > 1U && publication . entries . back() . image == nullptr)
            {
            publication . entries . pop_back();
            }
        current_ = std::move(publication);
        }
    } // namespace tajs::renderer
