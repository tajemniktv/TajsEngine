#pragma once

#include <DirectXMath.h>

#include <cstdint>
#include <memory>
#include <vector>

namespace tajs::assets {

struct ImageAsset {
    std::vector<std::uint8_t> encoded;
};

enum class TextureAddress { Repeat, Clamp, Mirror };

struct TextureBinding {
    std::shared_ptr<const ImageAsset> image;
    unsigned texcoord = 0;
    TextureAddress address_u = TextureAddress::Repeat;
    TextureAddress address_v = TextureAddress::Repeat;

    bool operator==(const TextureBinding &) const = default;
};

struct SurfaceMaterial {
    DirectX::XMFLOAT3 base_color{0.55f, 0.45f, 0.35f};
    float roughness = 0.62f;
    float metallic = 0;
    float opacity = 1;
    float alpha_cutoff = 0;
    float normal_scale = 1;
    float occlusion_strength = 1;
    DirectX::XMFLOAT3 emission{};
    TextureBinding base_color_texture, metallic_roughness_texture, normal_texture, occlusion_texture, emissive_texture;
    bool double_sided = true;
};

} // namespace tajs::assets
