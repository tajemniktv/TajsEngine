#pragma once

#include <DirectXMath.h>

#include <cstdint>
#include <memory>
#include <vector>

namespace tajs::assets
    {
    struct ImageAsset
        {
        std::vector <std::uint8_t> encoded;
        };

    enum class TextureAddress { Repeat, Clamp, Mirror };

    enum class TextureColorSpace { Automatic, SRgb, Linear };

    enum class TextureCompression { None, BC1, BC3, BC5, BC7 };

    struct TextureBinding
        {
        std::shared_ptr <const ImageAsset> image;
        unsigned                           texcoord      = 0;
        TextureAddress                     address_u     = TextureAddress::Repeat;
        TextureAddress                     address_v     = TextureAddress::Repeat;
        TextureColorSpace                  color_space   = TextureColorSpace::Automatic;
        TextureCompression                 compression   = TextureCompression::None;
        bool                               generate_mips = true;

        bool operator==(const TextureBinding &) const = default;
        };

    struct SurfaceMaterial
        {
        DirectX::XMFLOAT3 base_color{0.55f, 0.45f, 0.35f};
        float             roughness          = 0.62f;
        float             metallic           = 0;
        float             opacity            = 1;
        float             alpha_cutoff       = 0;
        float             normal_scale       = 1;
        float             occlusion_strength = 1;
        DirectX::XMFLOAT3 emission{};
        TextureBinding    base_color_texture, metallic_roughness_texture, normal_texture, occlusion_texture, emissive_texture;
        bool              double_sided = true;

        float             index_of_refraction = 1.5f;
        float             specular_factor     = 1;
        DirectX::XMFLOAT3 specular_color{1, 1, 1};
        float             coat              = 0;
        float             coat_roughness    = 0;
        float             coat_normal_scale = 1;
        DirectX::XMFLOAT3 sheen_color{};
        float             sheen_roughness = 0;
        float             transmission    = 0;
        float             thickness_m     = 0;
        DirectX::XMFLOAT3 attenuation_color{1, 1, 1};
        float             attenuation_distance_m = 0; // Zero denotes infinite attenuation distance.
        float             diffuse_transmission   = 0;
        DirectX::XMFLOAT3 diffuse_transmission_color{1, 1, 1};
        float             dispersion = 0;
        bool              unlit      = false;

        TextureBinding specular_texture,             specular_color_texture;
        TextureBinding coat_texture,                 coat_roughness_texture, coat_normal_texture;
        TextureBinding sheen_color_texture,          sheen_roughness_texture;
        TextureBinding transmission_texture,         thickness_texture;
        TextureBinding diffuse_transmission_texture, diffuse_transmission_color_texture;
        };
    } // namespace tajs::assets
