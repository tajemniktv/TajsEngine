#include "engine/assets/material_animation.h"
#include "engine/renderer/transport/packed_tangent.h"

#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <numbers>
#include <stdexcept>

namespace {
using namespace tajs;
void require(bool condition, char const* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

template <class Function> void rejects(Function function) {
    bool failed = false;
    try {
        function();
    } catch (std::exception const&) {
        failed = true;
    }
    require(failed, "An invalid material animation parameter must be rejected.");
}

void parameters() {
    using assets::apply_gltf_material_property;
    using assets::gltf_material_property_components;
    assets::SurfaceMaterial material;
    require(gltf_material_property_components("pbrMetallicRoughness/baseColorFactor") == 4U &&
                gltf_material_property_components("pbrMetallicRoughness/baseColorFactor/3") == 1U &&
                gltf_material_property_components("extensions/KHR_materials_iridescence/iridescenceIor") == 1U &&
                !gltf_material_property_components("pbrMetallicRoughness/roughnessFactor/0") &&
                !gltf_material_property_components("extensions/KHR_materials_unknown/factor") &&
                !gltf_material_property_components("emissiveFactor/3"),
            "Pointer property shapes and vector bounds must match the glTF object model.");
    constexpr std::array rgba{0.2F, 0.4F, 0.6F, 0.8F};
    require(apply_gltf_material_property(material, "pbrMetallicRoughness/baseColorFactor", rgba), "An authored factor must apply.");
    require(!apply_gltf_material_property(material, "pbrMetallicRoughness/baseColorFactor", rgba),
            "Identical samples must not republish materials.");
    require(material.base_color.x == .2F && material.base_color.z == .6F && material.opacity == .8F,
            "RGBA must preserve opacity separately.");
    constexpr std::array alpha{.35F};
    apply_gltf_material_property(material, "pbrMetallicRoughness/baseColorFactor/3", alpha);
    require(material.opacity == .35F && material.base_color.x == .2F, "A vector-element track must touch only that component.");
    rejects([&] { apply_gltf_material_property(material, "pbrMetallicRoughness/baseColorFactor", std::array{.9F, .9F, .9F, 1.1F}); });
    require(material.base_color.x == .2F && material.opacity == .35F, "Rejected RGBA samples must roll back every component.");
    apply_gltf_material_property(material, "extensions/KHR_materials_iridescence/iridescenceThicknessMinimum", std::array{800.F});
    apply_gltf_material_property(material, "extensions/KHR_materials_iridescence/iridescenceThicknessMaximum", std::array{40.F});
    require(material.iridescence_thickness_min_nm == 800 && material.iridescence_thickness_max_nm == 40,
            "Reversed thin-film thickness endpoints are explicitly valid glTF.");
    rejects([&] { apply_gltf_material_property(material, "extensions/KHR_materials_iridescence/iridescenceIor", std::array{0.F}); });
    rejects([&] { apply_gltf_material_property(material, "extensions/KHR_materials_anisotropy/anisotropyStrength", std::array{2.F}); });
    apply_gltf_material_property(material, "extensions/KHR_materials_anisotropy/anisotropyRotation", std::array{-3.F});
    apply_gltf_material_property(material, "extensions/KHR_materials_pbrSpecularGlossiness/glossinessFactor", std::array{.7F});
    require(material.anisotropy_rotation == -3 && material.glossiness == .7F, "Advanced optical tracks must address native values.");
    apply_gltf_material_property(material, "extensions/KHR_materials_retroreflection/retroreflectionFactor", std::array{.35F});
    apply_gltf_material_property(material, "extensions/KHR_materials_scatter/scatterStrengthFactor", std::array{.8F});
    apply_gltf_material_property(material, "extensions/KHR_materials_scatter/multiscatterColorFactor", std::array{.2F, .4F, .7F});
    apply_gltf_material_property(material, "extensions/KHR_materials_scatter/scatterAnisotropy", std::array{-.99999994F});
    require(material.retroreflection == .35F && material.scatter == .8F && material.multiscatter_color.z == .7F &&
                material.scatter_anisotropy == -.99999994F,
            "Scattering and retroreflection pointer tracks must preserve their native physical parameters.");
    rejects([&] { apply_gltf_material_property(material, "extensions/KHR_materials_scatter/scatterAnisotropy", std::array{-1.F}); });
    rejects([&] { apply_gltf_material_property(material, "extensions/KHR_materials_scatter/scatterAnisotropy", std::array{1.F}); });
    rejects([&] {
        apply_gltf_material_property(material, "extensions/KHR_materials_scatter/multiscatterColorFactor", std::array{.1F, 2.F, .3F});
    });
    require(material.multiscatter_color.x == .2F, "Invalid scatter-color samples must leave every authored channel intact.");
    material.emission = {};
    material.emission_strength = 0;
    apply_gltf_material_property(material, "emissiveFactor", std::array{.5F, .25F, .125F});
    apply_gltf_material_property(material, "extensions/KHR_materials_emissive_strength/emissiveStrength", std::array{12.F});
    require(material.emission.x == .5F && material.emission_strength == 12,
            "Emissive factor and strength must animate independently from an initially black source.");
    constexpr std::string_view transform = "extensions/KHR_materials_iridescence/iridescenceTexture/extensions/KHR_texture_transform/";
    apply_gltf_material_property(material, std::string(transform) + "offset", std::array{2.F, -4.F});
    apply_gltf_material_property(material, std::string(transform) + "scale/1", std::array{-.5F});
    apply_gltf_material_property(material, std::string(transform) + "rotation", std::array{1.25F});
    require(material.iridescence_texture.transform.offset == std::array{2.F, -4.F} &&
                material.iridescence_texture.transform.scale == std::array{1.F, -.5F} &&
                material.iridescence_texture.transform.rotation == 1.25F,
            "Texture vector and scalar tracks must preserve the complete affine transform.");
    rejects([&] { apply_gltf_material_property(material, "emissiveFactor/0", std::array{std::numeric_limits<float>::infinity()}); });
    require(material.emission.x == .5F, "Nonfinite animation samples must not leak into GPU material buffers.");
}

void tangent_packing() {
    using renderer::pack_ray_tangent;
    using renderer::unpack_ray_tangent;
    require(pack_ray_tangent({0, 0, 1, 1}) == 0x4000'0000U && pack_ray_tangent({1, 0, 0, -1}) == 0xc000'3fffU &&
                pack_ray_tangent({0, 1, 0, 1}) == 0x5fff'8000U,
            "Packed tangent fields must match the explicit GPU bit layout.");
    require(pack_ray_tangent({0, 0, 0, 1}) == 0U && pack_ray_tangent({1, 0, 0, 0}) == 0U &&
                pack_ray_tangent({1, 0, 0, std::numeric_limits<float>::quiet_NaN()}) == 0U && unpack_ray_tangent(0U).w == 0,
            "Absent and degenerate tangents need an explicit derivative-frame fallback.");
    double maximum = 0;
    for (int x = -32; x <= 32; ++x) {
        for (int y = -32; y <= 32; ++y) {
            for (int z = -32; z <= 32; ++z) {
                if (x == 0 && y == 0 && z == 0) {
                    continue;
                }
                double const length = std::sqrt(static_cast<double>(x * x + y * y + z * z));
                for (float sign : {-1.F, 1.F}) {
                    DirectX::XMFLOAT4 const source{static_cast<float>(x / length), static_cast<float>(y / length),
                                                   static_cast<float>(z / length), sign};
                    auto const              decoded = unpack_ray_tangent(pack_ray_tangent(source));
                    double const            magnitude =
                        std::sqrt(static_cast<double>(decoded.x) * decoded.x + static_cast<double>(decoded.y) * decoded.y +
                                  static_cast<double>(decoded.z) * decoded.z);
                    double const cosine =
                        (x * static_cast<double>(decoded.x) + y * static_cast<double>(decoded.y) + z * static_cast<double>(decoded.z)) /
                        (length * magnitude);
                    maximum = std::max(maximum, std::acos(std::clamp(cosine, -1.0, 1.0)));
                    require(decoded.w == sign, "Tangent handedness must survive octahedral quantization exactly.");
                }
            }
        }
    }
    require(maximum < .01 * std::numbers::pi / 180.0, "Packed tangent angular error exceeded the measured regression bound.");
    std::cout << "SNORM15 tangent maximum grid error: " << maximum * 180.0 / std::numbers::pi << " degrees\n";
}
} // namespace

int main() {
    try {
        parameters();
        tangent_packing();
        return 0;
    } catch (std::exception const& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
