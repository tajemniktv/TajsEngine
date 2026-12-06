#include "engine/renderer/materials/material_textures.h"

#include "engine/assets/texture_product.h"
#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/descriptors/descriptor_heap.h"

#include <algorithm>
#include <stdexcept>
#include <format>

namespace tajs::renderer
    {
    namespace
        {
        using graphics::TextureColorSpace;

        struct Request
            {
            std::shared_ptr <const assets::ImageAsset> image;
            MaterialTextures::Key                      key;
            };

        MaterialTextures::Key texture_key(const assets::TextureBinding & binding, TextureColorSpace fallback)
            {
            const auto space = binding . color_space == assets::TextureColorSpace::Automatic ?
                                   fallback :
                                   binding . color_space == assets::TextureColorSpace::SRgb ?
                                       TextureColorSpace::Srgb :
                                       TextureColorSpace::Linear;
            return {binding . image . get(), space, binding . compression, binding . generate_mips};
            }
        } // namespace

    std::size_t MaterialTextures::KeyHash::operator()(const Key & key) const noexcept
        {
        return std::hash <const assets::ImageAsset *>{}(key . image) ^
               (static_cast <std::size_t>(key . color_space) << 1) ^ (static_cast <std::size_t>(key . compression) << 2) ^
               static_cast <std::size_t>(key . mipmaps);
        }

    std::uint32_t MaterialTextures::Publication::binding(
            const assets::TextureBinding & binding,
            TextureColorSpace              color_space
            ) const
        {
        if (binding . image == nullptr)
            {
            return 0U;
            }
        const auto slot  = slots . find(texture_key(binding, color_space));
        const auto index = slot == slots . end() ? 0U : slot -> second;
        if (index == 0U)
            {
            throw std::logic_error("A material references a texture outside the publication.");
            }
        const auto sampler   = 3U * static_cast <unsigned>(binding . address_u) + static_cast <unsigned>(binding . address_v);
        const auto normal_xy = binding . compression == assets::TextureCompression::BC5 ? 1U << 21U : 0U;
        return index | (binding . texcoord << 16U) | (sampler << 17U) | normal_xy;
        }

    unsigned MaterialTextures::capacity_for(graphics::Device & device)
        {
        D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
        graphics::check(
                        device . native() . CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, UINT{sizeof(options)}),
                        "Read D3D12 resource binding tier"
                       );
        return options . ResourceBindingTier >= D3D12_RESOURCE_BINDING_TIER_2 ? extended_capacity : tier1_capacity;
        }

    const graphics::SampledTexture * MaterialTextures::sampled_image(const assets::ImageAsset & image) const
        {
        for (const auto & entry : current_ . entries)
            {
            if (entry . image . get() == &image && entry . texture . resource != nullptr)
                return &entry . texture;
            }
        return nullptr;
        }

    MaterialTextures::MaterialTextures(
            graphics::Device &               device,
            const graphics::DescriptorHeap & heap,
            unsigned                         first_slot,
            unsigned                         capacity
            )
        : device_(device),
          heap_(heap),
          first_slot_(first_slot),
          capacity_(capacity)
        {
        const unsigned initial_bindings = capacity == tier1_capacity ? capacity : 1U;
        for (unsigned index = 0U; index < initial_bindings; ++index)
            {
            write_descriptor(index, {});
            }
        }

    MaterialTextures::Publication MaterialTextures::prepare(std::span <const SceneInstance> instances)
        {
        std::vector <Request> requests;
        Publication           publication;
        const auto            add = [&](const assets::TextureBinding & binding, TextureColorSpace color_space, bool normal = false)
            {
            if (binding . image == nullptr)
                {
                return;
                }
            const auto key = texture_key(binding, color_space);
            if (key . compression == assets::TextureCompression::BC5 && (!normal || key . color_space != TextureColorSpace::Linear))
                {
                throw std::invalid_argument("BC5 requires a linear normal-map binding.");
                }
            auto & requested_slot = publication . slots[key];
            if (requested_slot == 0U)
                {
                if (requests . size() == capacity_ - 1U)
                    {
                    throw std::length_error(std::format("This adapter supports {} material texture views per scene.", capacity_ - 1U));
                    }
                requested_slot = capacity_;
                requests . push_back({binding . image, key});
                }
            };
        for (const auto & instance : instances)
            {
            const auto & m = instance . material;
            add(m . base_color_texture, TextureColorSpace::Srgb);
            add(m . metallic_roughness_texture, TextureColorSpace::Linear);
            add(m . normal_texture, TextureColorSpace::Linear, true);
            add(m . occlusion_texture, TextureColorSpace::Linear);
            add(m . emissive_texture, TextureColorSpace::Srgb);
            add(m . specular_texture, TextureColorSpace::Linear);
            add(m . specular_color_texture, TextureColorSpace::Srgb);
            add(m . coat_texture, TextureColorSpace::Linear);
            add(m . coat_roughness_texture, TextureColorSpace::Linear);
            add(m . coat_normal_texture, TextureColorSpace::Linear, true);
            add(m . sheen_color_texture, TextureColorSpace::Srgb);
            add(m . sheen_roughness_texture, TextureColorSpace::Linear);
            add(m . transmission_texture, TextureColorSpace::Linear);
            add(m . thickness_texture, TextureColorSpace::Linear);
            add(m . diffuse_transmission_texture, TextureColorSpace::Linear);
            add(m . diffuse_transmission_color_texture, TextureColorSpace::Srgb);
            }

        publication . entries . resize(std::max(current_ . entries . size(), requests . size() + 1U));
        for (unsigned index = 1U; index < current_ . entries . size(); ++index)
            {
            const auto & old   = current_ . entries[index];
            const auto   match = publication . slots . find(old . key);
            if (match != publication . slots . end())
                {
                publication . entries[index] = old;
                match -> second              = index;
                }
            }

        std::vector <unsigned> new_slots;
        unsigned               free_slot = 1U;
        for (const auto & needed : requests)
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
            publication . entries[free_slot] = {needed . image, needed . key, {}};
            slot                             = free_slot;
            new_slots . push_back(free_slot++);
            }
        if (new_slots . empty())
            return publication;

        const auto                                          cache = assets::derived_data_options();
        std::vector <assets::TextureProduct>                products;
        std::vector <graphics::SampledTextureProductUpload> uploads;
        products . reserve(new_slots . size());
        uploads . reserve(new_slots . size());
        for (const auto slot : new_slots)
            {
            const auto & entry       = publication . entries[slot];
            const auto & key         = entry . key;
            const auto   color_space = key . color_space == TextureColorSpace::Srgb ?
                                         assets::TextureColorSpace::SRgb :
                                         assets::TextureColorSpace::Linear;
            products . push_back(
                                 assets::build_texture_product(
                                                               assets::decoded_texture(entry . image -> encoded, 0U, cache),
                                                               {color_space, key . compression, key . mipmaps},
                                                               cache
                                                              )
                                );
            uploads . push_back({products . back(), L"Scene material texture"});
            }
        auto textures = graphics::upload_sampled_texture_products(device_, uploads);
        for (std::size_t index = 0U; index < new_slots . size(); ++index)
            {
            publication . entries[new_slots[index]] . texture = std::move(textures[index]);
            }
        publication . uploads = static_cast <unsigned>(new_slots . size());
        return publication;
        }

    void MaterialTextures::write_descriptor(unsigned index, const Entry & entry) const
        {
        const auto slot = heap_ . cpu(first_slot_ + index);
        if (entry . texture . resource != nullptr)
            {
            entry . texture . write_srv(device_ . native(), slot);
            return;
            }
        const D3D12_SHADER_RESOURCE_VIEW_DESC view{
                .Format                  = DXGI_FORMAT_R8G8B8A8_UNORM,
                .ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D,
                .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
                .Texture2D               = {0U, 1U, 0U, 0.0F}
                };
        device_ . native() . CreateShaderResourceView(nullptr, &view, slot);
        }

    void MaterialTextures::retiring_resources(const Publication & publication, std::vector <ID3D12Resource *> & resources) const
        {
        for (unsigned index = 1U; index < current_ . entries . size(); ++index)
            {
            const auto previous = current_ . entries[index] . texture . resource . Get();
            if (previous != nullptr && previous != publication . entries[index] . texture . resource . Get())
                {
                resources . push_back(previous);
                }
            }
        }

    void MaterialTextures::publish(Publication publication)
        {
        for (unsigned index = 1U; index < publication . entries . size(); ++index)
            {
            const auto & entry    = publication . entries[index];
            const auto   previous = index < current_ . entries . size() ? current_ . entries[index] . texture . resource . Get() : nullptr;
            if (entry . texture . resource . Get() != previous)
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
