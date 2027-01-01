#pragma once

#include "engine/platform/mapped_file.h"
#include <DirectXMath.h>

#include <cstdint>
#include <array>
#include <memory>
#include <optional>
#include <stdexcept>
#include <vector>

namespace tajs::assets {
struct DensityField;
class AbsorptionSpectrum;
struct ImageAsset {
    // Writers can construct small images inline. Readers use bytes() for both
    // owned and immutable file-backed payloads.
    std::vector<std::uint8_t> encoded;
    platform::MappedFile      backing{};
    std::span<std::uint8_t const> bytes() const { return encoded.empty() ? backing.bytes() : std::span<std::uint8_t const>(encoded); }
    static ImageAsset imported(std::span<std::uint8_t const> data) {
        if (data.size() > UINT32_MAX) {
            throw std::length_error("Image exceeds the native catalog's 32-bit object size.");
        }
        if (data.size() >= 256U * 1024U) {
            return {.encoded = {}, .backing = platform::MappedFile::snapshot(data)};
        }
        return {{data.begin(), data.end()}};
    }
};

enum class TextureAddress { Repeat, Clamp, Mirror };

enum class TextureFilter { Linear, Nearest };
enum class TextureMipFilter { Linear, Nearest, None };

struct TextureSampling {
    TextureFilter    minification = TextureFilter::Linear;
    TextureFilter    magnification = TextureFilter::Linear;
    TextureMipFilter mipmaps = TextureMipFilter::Linear;

    bool operator==(TextureSampling const&) const = default;
};

constexpr bool valid_texture_sampling(TextureSampling const& sampling) {
    return sampling.minification >= TextureFilter::Linear && sampling.minification <= TextureFilter::Nearest &&
           sampling.magnification >= TextureFilter::Linear && sampling.magnification <= TextureFilter::Nearest &&
           sampling.mipmaps >= TextureMipFilter::Linear && sampling.mipmaps <= TextureMipFilter::None;
}

enum class TextureColorSpace { Automatic, SRgb, Linear };

enum class TextureCompression { None, BC1, BC3, BC5, BC7, BC4, BC5MetallicRoughness };
[[nodiscard]] constexpr bool requires_linear_slot(TextureCompression format) {
    using enum TextureCompression;
    return format == BC5 || format == BC4 || format == BC5MetallicRoughness;
}

enum class RoughnessChannel { One, Red, Green, Blue, Alpha };

struct MetallicRoughnessChannels {
    RoughnessChannel roughness = RoughnessChannel::Green;
    RoughnessChannel metallic = RoughnessChannel::Blue;
    bool             invert_roughness = false;

    bool operator==(MetallicRoughnessChannels const&) const = default;
};

constexpr bool valid_metallic_roughness_channels(MetallicRoughnessChannels const& channels) {
    using enum RoughnessChannel;
    return channels.roughness >= One && channels.roughness <= Alpha && channels.metallic >= One && channels.metallic <= Alpha &&
           (channels.roughness != One || channels.metallic != One) && (!channels.invert_roughness || channels.roughness != One);
}

struct TextureTransform {
    std::array<float, 2U> offset{0, 0};
    std::array<float, 2U> scale{1, 1};
    float                 rotation = 0; // Radians, counterclockwise around the UV origin.

    bool operator==(TextureTransform const&) const = default;
};

struct TextureMapping {
    unsigned         texcoord = 0;
    TextureAddress   address_u = TextureAddress::Repeat;
    TextureAddress   address_v = TextureAddress::Repeat;
    TextureTransform transform{};
    TextureSampling  sampling{};

    bool operator==(TextureMapping const&) const = default;
};

struct TextureBinding {
    std::shared_ptr<ImageAsset const> image;
    unsigned                          texcoord = 0;
    TextureAddress                    address_u = TextureAddress::Repeat;
    TextureAddress                    address_v = TextureAddress::Repeat;
    TextureColorSpace                 color_space = TextureColorSpace::Automatic;
    TextureCompression                compression = TextureCompression::None;
    bool                              generate_mips = true;
    unsigned                          max_dimension = 0;
    TextureTransform                  transform{};
    TextureSampling                   sampling{};

    bool operator==(TextureBinding const&) const = default;
};

inline TextureMapping texture_mapping(TextureBinding const& binding) {
    return {binding.texcoord, binding.address_u, binding.address_v, binding.transform, binding.sampling};
}

// An ordered opaque substrate overlay. The linear red mask is the overlay
// weight. Coverage and the substrate's optical boundary remain independent.
struct MaskedSurfaceLayer {
    TextureBinding    mask, color_map, metallic_roughness_map, normal_map;
    TextureBinding    metallic_map{};
    DirectX::XMFLOAT3 color{1, 1, 1};
    float             roughness = .5F;
    float             metallic = 0.F;
    float             normal_scale = 1.F;
};

struct SurfaceMaterial {
    DirectX::XMFLOAT3 base_color{0.5F, 0.5F, 0.5F};
    float             roughness = 0.5F;
    float             metallic = 0;
    float             opacity = 1;
    float             alpha_cutoff = 0;
    float             normal_scale = 1;
    float             occlusion_strength = 1;
    DirectX::XMFLOAT3 emission{};
    TextureBinding    base_color_texture, metallic_roughness_texture, normal_texture, occlusion_texture, emissive_texture;
    // Resolved B input when the two scalar fields cannot share one sample.
    TextureBinding metallic_texture{};
    bool           double_sided = true;

    float             index_of_refraction = 1.5F;
    float             specular_factor = 1;
    DirectX::XMFLOAT3 specular_color{1, 1, 1};
    float             coat = 0;
    float             coat_roughness = 0;
    float             coat_normal_scale = 1;
    DirectX::XMFLOAT3 sheen_color{};
    float             sheen_roughness = 0;
    float             transmission = 0;
    float             thickness_m = 0;
    DirectX::XMFLOAT3 attenuation_color{1, 1, 1};
    float             attenuation_distance_m = 0; // Zero denotes infinite attenuation distance.
    float             diffuse_transmission = 0;
    DirectX::XMFLOAT3 diffuse_transmission_color{1, 1, 1};
    float             dispersion = 0;
    bool              unlit = false;
    bool              alpha_blend = false;

    // Keep the source factor separate so animation can address emissiveFactor
    // and KHR_materials_emissive_strength independently, including from zero.
    float emission_strength = 1;
    float iridescence = 0;
    float iridescence_ior = 1.3F;
    float iridescence_thickness_min_nm = 100;
    float iridescence_thickness_max_nm = 400;
    float anisotropy = 0;
    float anisotropy_rotation = 0; // Radians counterclockwise from the surface tangent.
    // In this workflow base_color is diffuse, specular_color is measured RGB F0,
    // and roughness is derived from glossiness. No metalness conversion occurs.
    bool              specular_glossiness = false;
    float             glossiness = 1;
    float             retroreflection = 0;
    float             scatter = 0;
    DirectX::XMFLOAT3 multiscatter_color{1, 1, 1};
    float             scatter_anisotropy = 0;
    // Signed metres per unit of the linear height map's red channel. By
    // default this affects only shading. Each optional step splits triangles
    // into four before displacing vertices on supported static meshes.
    float bump_scale = 1;
    float displacement_steps = 0;
    bool  recessed_displacement = false;

    // An explicit oriented optical interface uses the ratio eta_inside /
    // eta_outside, which may be below one. Zero keeps the existing glTF IOR /
    // thickness contract. This is independent of participating-medium density.
    float interface_ior = 0;
    bool  interface_thin = false;
    bool  null_interface = false; // No BSDF; crossing only changes the medium.
    bool  medium_interface = false;
    // Homogeneous RGB absorption and scattering coefficients in inverse metres.
    // The authored geometric normal points from the inside toward the outside.
    DirectX::XMFLOAT3                         medium_inside_absorption{};
    DirectX::XMFLOAT3                         medium_inside_scattering{};
    float                                     medium_inside_anisotropy = 0;
    DirectX::XMFLOAT3                         medium_outside_absorption{};
    DirectX::XMFLOAT3                         medium_outside_scattering{};
    float                                     medium_outside_anisotropy = 0;
    std::shared_ptr<DensityField const>       medium_inside_density{};
    std::shared_ptr<DensityField const>       medium_outside_density{};
    std::shared_ptr<AbsorptionSpectrum const> medium_inside_spectrum{};
    std::shared_ptr<AbsorptionSpectrum const> medium_outside_spectrum{};

    bool hair = false;
    // RGB absorption in inverse strand radii. Default: PBRT's 1.3 eumelanin.
    DirectX::XMFLOAT3 hair_absorption{.5447F, .9061F, 1.781F};
    float             hair_beta_m = .3F;        // Longitudinal roughness.
    float             hair_beta_n = .3F;        // Azimuthal roughness.
    float             hair_alpha_degrees = 2.F; // Cuticle tilt.

    TextureBinding                    specular_texture, specular_color_texture;
    TextureBinding                    coat_texture, coat_roughness_texture, coat_normal_texture;
    TextureBinding                    sheen_color_texture, sheen_roughness_texture;
    TextureBinding                    transmission_texture, thickness_texture;
    TextureBinding                    diffuse_transmission_texture, diffuse_transmission_color_texture;
    TextureBinding                    iridescence_texture, iridescence_thickness_texture;
    TextureBinding                    anisotropy_texture, specular_glossiness_texture;
    TextureBinding                    retroreflection_texture, scatter_texture, multiscatter_color_texture;
    TextureBinding                    bump_texture;
    std::optional<MaskedSurfaceLayer> masked_layer{};
    std::optional<MaskedSurfaceLayer> masked_layer2{};
    TextureBinding                    paint_modifiers{};
};
} // namespace tajs::assets
