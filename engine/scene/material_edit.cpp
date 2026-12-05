#include "engine/scene/material_edit.h"

#include "engine/platform/image.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace tajs::scene {
namespace {
using assets::SurfaceMaterial;
using assets::TextureAddress;
using assets::TextureBinding;
using DirectX::XMFLOAT3;
using namespace material_detail;

constexpr auto first_texture = index(MaterialProperty::BaseColorTexture);
using Member = std::variant<XMFLOAT3 SurfaceMaterial::*, float SurfaceMaterial::*, bool SurfaceMaterial::*,
                            TextureBinding SurfaceMaterial::*>;
constexpr std::array<Member, material_property_count> members{
    &SurfaceMaterial::base_color, &SurfaceMaterial::roughness, &SurfaceMaterial::metallic, &SurfaceMaterial::emission,
    &SurfaceMaterial::opacity, &SurfaceMaterial::alpha_cutoff, &SurfaceMaterial::normal_scale,
    &SurfaceMaterial::occlusion_strength, &SurfaceMaterial::double_sided,
    &SurfaceMaterial::index_of_refraction, &SurfaceMaterial::specular_factor, &SurfaceMaterial::specular_color,
    &SurfaceMaterial::coat, &SurfaceMaterial::coat_roughness, &SurfaceMaterial::coat_normal_scale,
    &SurfaceMaterial::sheen_color, &SurfaceMaterial::sheen_roughness, &SurfaceMaterial::transmission,
    &SurfaceMaterial::thickness_m, &SurfaceMaterial::attenuation_color, &SurfaceMaterial::attenuation_distance_m,
    &SurfaceMaterial::diffuse_transmission, &SurfaceMaterial::diffuse_transmission_color,
    &SurfaceMaterial::dispersion, &SurfaceMaterial::unlit, &SurfaceMaterial::base_color_texture,
    &SurfaceMaterial::metallic_roughness_texture, &SurfaceMaterial::normal_texture, &SurfaceMaterial::occlusion_texture,
    &SurfaceMaterial::emissive_texture, &SurfaceMaterial::specular_texture, &SurfaceMaterial::specular_color_texture,
    &SurfaceMaterial::coat_texture, &SurfaceMaterial::coat_roughness_texture, &SurfaceMaterial::coat_normal_texture,
    &SurfaceMaterial::sheen_color_texture, &SurfaceMaterial::sheen_roughness_texture, &SurfaceMaterial::transmission_texture,
    &SurfaceMaterial::thickness_texture, &SurfaceMaterial::diffuse_transmission_texture,
    &SurfaceMaterial::diffuse_transmission_color_texture,
};

template<typename T>
bool equal(const T &left, const T &right) {
    return left == right;
}

bool equal(XMFLOAT3 left, XMFLOAT3 right) {
    return left.x == right.x && left.y == right.y && left.z == right.z;
}

const SurfaceMaterial &parent_material(const SceneObject &object) {
    static const SurfaceMaterial defaults;
    if (object.resolved_primitives && !object.resolved_primitives->empty()) {
        return object.resolved_primitives->front().material;
    }
    return object.mesh ? object.mesh->material : defaults;
}

TextureBinding SurfaceMaterial::*texture_member(MaterialProperty property) {
    if (!is_texture(property)) {
        throw std::invalid_argument("Expected a material texture slot.");
    }
    return std::get<TextureBinding SurfaceMaterial::*>(members[index(property)]);
}

SceneObject &material_object(SceneDocument &document, EntityId id, MaterialProperty property) {
    const auto object = std::ranges::find(document.objects, id, &SceneObject::id);
    if (id == 0 || object == document.objects.end()) {
        throw std::runtime_error(std::format("Scene entity {} was not found.", id));
    }
    if (!has_geometry(object->shape)) {
        throw std::runtime_error(std::format("Scene entity {} has no surface material.", id));
    }
    if (!material_property_available(*object, property)) {
        throw std::runtime_error("This mesh does not support the selected material property.");
    }
    return *object;
}

bool mark_override(SceneObject &object, MaterialProperty property) {
    if ((!object.mesh && !object.components.mesh_renderer) || object.material_overrides.test(index(property))) {
        return false;
    }
    object.material_overrides.set(index(property));
    return true;
}

void validate(float amount, MaterialProperty property) {
    if (!std::isfinite(amount)) {
        throw std::runtime_error("Enter a finite material value.");
    }
    switch (material_property_metadata(property).range) {
        case MaterialPropertyRange::Finite:
        case MaterialPropertyRange::NotNumeric:
            return;
        case MaterialPropertyRange::IndexOfRefraction:
            if (amount != 0 && amount < 1) {
                throw std::runtime_error("Index of refraction must be at least 1, or 0 for the glTF compatibility mode.");
            }
            return;
        case MaterialPropertyRange::Nonnegative:
            if (amount < 0) {
                throw std::runtime_error("This material factor must be nonnegative.");
            }
            return;
        case MaterialPropertyRange::UnitInterval:
            if (amount < 0 || amount > 1) {
                throw std::runtime_error("This material factor must be between 0 and 1.");
            }
    }
}

void validate(XMFLOAT3 color, MaterialProperty property) {
    const bool allow_hdr = material_property_metadata(property).range == MaterialPropertyRange::Nonnegative;
    for (float channel : {color.x, color.y, color.z}) {
        if (!std::isfinite(channel) || channel < 0 || (!allow_hdr && channel > 1)) {
            throw std::runtime_error(allow_hdr ? "Material color channels must be finite and nonnegative." :
                                                "Material color channels must be between 0 and 1.");
        }
    }
}

void validate(bool, MaterialProperty) {}

void validate_texture(const assets::MeshAsset *mesh, MaterialProperty property, const TextureBinding &binding) {
    if (!binding.image) {
        return;
    }
    const auto texcoords = mesh ? mesh->texcoord_mask : 1;
    const auto tangent_uv = mesh ? mesh->tangent_texcoord : 0;
    if (binding.texcoord > 1 || !(texcoords & (1U << binding.texcoord)) ||
        (property == MaterialProperty::NormalTexture && binding.texcoord != tangent_uv)) {
        throw std::runtime_error("This mesh has no compatible UV or tangent channel for the selected texture.");
    }
    if (binding.address_u > TextureAddress::Mirror || binding.address_v > TextureAddress::Mirror) {
        throw std::runtime_error("A texture address mode must be repeat, clamp, or mirror.");
    }
}
} // namespace

bool material_property_available(const SceneObject &object, MaterialProperty property) {
    if (!has_geometry(object.shape) || index(property) >= material_property_count) {
        return false;
    }
    if (property == MaterialProperty::DoubleSided) {
        return object.mesh != nullptr || object.components.mesh_renderer.has_value();
    }
    if (is_texture(property)) {
        if (!object.mesh) {
            return object.shape != Shape::Mesh || object.components.mesh_renderer.has_value();
        }
        if (object.material_overrides.test(index(property))) {
            return true;
        }
        return property != MaterialProperty::NormalTexture ? object.mesh->texcoord_mask != 0 :
               object.mesh->tangent_texcoord <= 1 &&
               (object.mesh->texcoord_mask & (1U << object.mesh->tangent_texcoord)) != 0;
    }
    return true;
}

bool material_overridden(const SceneObject &object, MaterialProperty property) {
    if (!material_property_available(object, property)) {
        return false;
    }
    if (object.components.mesh_renderer) return object.material_overrides.test(index(property));
    return object.material_overrides.test(index(property)) ||
           std::visit([&](auto member) { return !equal(object.material.*member, parent_material(object).*member); },
                      members[index(property)]);
}

MaterialValue material_property_value(const SceneObject &object, MaterialProperty property) {
    return material_property_value(object.material, property);
}

MaterialValue material_property_value(const SurfaceMaterial &material, MaterialProperty property) {
    return std::visit([&](auto member) -> MaterialValue {
        using Type = std::decay_t<decltype(material.*member)>;
        if constexpr (std::is_same_v<Type, TextureBinding>) {
            throw std::invalid_argument("Use the material texture API for texture slots.");
        } else {
            return material.*member;
        }
    }, members.at(index(property)));
}

bool material_detail::set_value(SceneObject &object, MaterialProperty property, const MaterialValue &value) {
    if (!material_property_available(object, property) || is_texture(property)) {
        throw std::invalid_argument("This mesh does not support the selected material factor.");
    }
    const bool changed = set_value(object.material, property, value);
    return mark_override(object, property) || changed;
}

bool material_detail::set_value(SurfaceMaterial &material, MaterialProperty property, const MaterialValue &value) {
    return std::visit([&](auto member) -> bool {
        using Type = std::decay_t<decltype(material.*member)>;
        if constexpr (!std::is_same_v<Type, TextureBinding>) {
            if (const auto *typed = std::get_if<Type>(&value)) {
                validate(*typed, property);
                const bool changed = !equal(material.*member, *typed);
                material.*member = *typed;
                return changed;
            }
        }
        throw std::invalid_argument("The value does not match the material property's type.");
    }, members.at(index(property)));
}

bool set_material_property(SceneDocument &document, EntityId entity, MaterialProperty property, const MaterialValue &value) {
    return set_value(material_object(document, entity, property), property, value);
}

bool set_material_roughness(SceneDocument &document, EntityId entity, float roughness) {
    return set_material_property(document, entity, MaterialProperty::Roughness, roughness);
}

bool reset_material_property(SceneDocument &document, EntityId entity, MaterialProperty property) {
    auto &object = material_object(document, entity, property);
    if (!material_overridden(object, property)) {
        return false;
    }
    std::visit([&](auto member) { object.material.*member = parent_material(object).*member; }, members[index(property)]);
    object.material_overrides.reset(index(property));
    if (is_texture(property)) {
        object.material_texture_sources[index(property) - first_texture].clear();
    }
    return true;
}

const TextureBinding &material_texture(const SceneObject &object, MaterialProperty property) {
    return material_texture(object.material, property);
}

const TextureBinding &material_texture(const SurfaceMaterial &material, MaterialProperty property) {
    return material.*texture_member(property);
}

void material_detail::set_texture_binding(SurfaceMaterial &material, MaterialProperty property, TextureBinding binding) {
    material.*texture_member(property) = std::move(binding);
}

const std::filesystem::path &material_texture_source(const SceneObject &object, MaterialProperty property) {
    if (!is_texture(property)) {
        throw std::invalid_argument("Expected a material texture slot.");
    }
    return object.material_texture_sources[index(property) - first_texture];
}

std::shared_ptr<const assets::ImageAsset> material_detail::load_image(const std::filesystem::path &path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    const std::streamoff length = input.tellg();
    if (length <= 0 || length > (1LL << 30)) {
        throw std::runtime_error("Could not read the material image or its payload is too large.");
    }
    auto image = std::make_shared<assets::ImageAsset>();
    image->encoded.resize(static_cast<std::size_t>(length));
    input.seekg(0);
    if (!input.read(reinterpret_cast<char *>(image->encoded.data()), static_cast<std::streamsize>(length))) {
        throw std::runtime_error("Could not finish reading the material image.");
    }
    static_cast<void>(platform::decode_texture_image(image->encoded));
    return image;
}

bool material_detail::set_texture(SceneObject &object, MaterialProperty property, std::filesystem::path source,
                                  TextureBinding binding) {
    const auto member = texture_member(property);
    if (!has_geometry(object.shape) || (object.shape == Shape::Mesh && !object.mesh && !object.components.mesh_renderer)) {
        throw std::runtime_error("This mesh has no compatible texture coordinates for the selected slot.");
    }
    if (object.mesh || !object.components.mesh_renderer) validate_texture(object.mesh.get(), property, binding);
    auto &old_source = object.material_texture_sources[index(property) - first_texture];
    const bool changed = old_source != source || object.material.*member != binding;
    const bool authored = mark_override(object, property);
    old_source = std::move(source);
    object.material.*member = std::move(binding);
    return changed || authored;
}

bool set_material_texture(SceneDocument &document, EntityId entity, MaterialProperty property,
                          const std::filesystem::path &source, std::optional<unsigned> texcoord,
                          TextureAddress address_u, TextureAddress address_v) {
    auto &object = material_object(document, entity, property);
    const auto &current = material_texture(object, property);
    if (source.empty()) {
        return set_texture(object, property, {}, {});
    }
    auto path = std::filesystem::weakly_canonical(std::filesystem::absolute(source));
    auto image = load_image(path);
    // The same file and bytes share an image allocation across texture roles and instances.
    for (const auto &candidate : document.objects) {
        for (auto slot = first_texture; slot < material_property_count; ++slot) {
            const auto other_property = static_cast<MaterialProperty>(slot);
            const auto &other = material_texture(candidate, other_property);
            if (other.image && material_texture_source(candidate, other_property) == path &&
                other.image->encoded == image->encoded) {
                image = other.image;
                break;
            }
        }
    }
    const auto default_uv = !object.mesh ? 0U : property == MaterialProperty::NormalTexture ? object.mesh->tangent_texcoord :
                            (object.mesh->texcoord_mask & 1 ? 0U : 1U);
    TextureBinding binding{image, texcoord.value_or(current.image ? current.texcoord : default_uv),
                           !texcoord && current.image ? current.address_u : address_u,
                           !texcoord && current.image ? current.address_v : address_v};
    return set_texture(object, property, std::move(path), std::move(binding));
}

SurfaceMaterial resolve_native_material(const SceneObject &object, const ResolvedPrimitive &primitive) {
    auto material = primitive.material;
    if (object.material_overrides.any()) {
        for (std::size_t slot = 0; slot < members.size(); ++slot) {
            if (!object.material_overrides.test(slot)) continue;
            std::visit([&](auto member) { material.*member = object.material.*member; }, members[slot]);
        }
    }
    return material;
}

void validate_native_material_geometry(const SceneObject &object, const ResolvedPrimitive &primitive) {
    const auto material = resolve_native_material(object, primitive);
    for (std::size_t slot = first_texture; slot < members.size(); ++slot) {
        const auto property = static_cast<MaterialProperty>(slot);
        validate_texture(primitive.mesh.get(), property, material.*texture_member(property));
    }
}

} // namespace tajs::scene
