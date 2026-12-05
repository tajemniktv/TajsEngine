#include "engine/scene/document.h"
#include "engine/scene/native_project.h"
#include "engine/scene/components.h"
#include "engine/core/log.h"

#include "engine/assets/gltf.h"
#include "engine/platform/atomic_file.h"
#include "engine/scene/material_edit.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cwctype>
#include <format>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <limits>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace tajs::scene {
namespace {
using namespace DirectX;
using Point = XMFLOAT3;

constexpr EntityId exhausted_entity_id = std::numeric_limits<EntityId>::max();

struct RenderNumber {
    std::string_view name;
    float RenderSettings::*member;
    float minimum;
    float maximum;
    bool omit_default = false;
};

constexpr RenderNumber render_numbers[] = {
    {"exposure_ev", &RenderSettings::exposure_ev, RenderSettings::min_exposure_ev, RenderSettings::max_exposure_ev},
    {"ao_radius", &RenderSettings::ao_radius, RenderSettings::min_ao_radius, RenderSettings::max_ao_radius},
    {"ao_intensity", &RenderSettings::ao_intensity, RenderSettings::min_ao_intensity, RenderSettings::max_ao_intensity},
    {"reflection_range", &RenderSettings::reflection_range,
     RenderSettings::min_reflection_range, RenderSettings::max_reflection_range},
    {"reflection_strength", &RenderSettings::reflection_strength,
     RenderSettings::min_reflection_strength, RenderSettings::max_reflection_strength},
    {"shadow_filter_scale", &RenderSettings::shadow_filter_scale,
     RenderSettings::min_shadow_filter_scale, RenderSettings::max_shadow_filter_scale},
    {"probe_spacing", &RenderSettings::probe_spacing, RenderSettings::min_probe_spacing, RenderSettings::max_probe_spacing, true},
    {"probe_radius", &RenderSettings::probe_radius, RenderSettings::min_probe_radius, RenderSettings::max_probe_radius, true},
    {"probe_strength", &RenderSettings::probe_strength, RenderSettings::min_probe_strength, RenderSettings::max_probe_strength, true}
};

Point read_point(std::istream &input) {
    Point point{};
    if (!(input >> point.x >> point.y >> point.z) ||
        !std::isfinite(point.x) || !std::isfinite(point.y) || !std::isfinite(point.z)) {
        throw std::runtime_error("Expected three finite numbers.");
    }
    return point;
}

Point read_color(std::istream &input) {
    const auto color = read_point(input);
    if (std::min({color.x, color.y, color.z}) < 0 || std::max({color.x, color.y, color.z}) > 1) {
        throw std::runtime_error("Color components must be between 0 and 1.");
    }
    return color;
}

Point read_size(std::istream &input) {
    const auto size = read_point(input);
    if (std::min({size.x, size.y, size.z}) <= 0) {
        throw std::runtime_error("Dimensions and scale must be positive.");
    }
    return size;
}

std::uint64_t read_unsigned(std::istream &input, const char *message) {
    std::string token;
    std::uint64_t value = 0;
    input >> token;
    const auto [end, error] = std::from_chars(token.data(), token.data() + token.size(), value);
    if (error != std::errc{} || end != token.data() + token.size()) {
        throw std::runtime_error(message);
    }
    return value;
}

EntityId read_id(std::istream &input) {
    constexpr auto message = "Expected a positive integer ID.";
    const EntityId value = read_unsigned(input, message);
    if (value == 0) {
        throw std::runtime_error(message);
    }
    return value;
}

bool at_end(std::istream &input) {
    input >> std::ws;
    const auto next = input.peek();
    return next == '#' || next == std::char_traits<char>::eof();
}

void read_flag(std::istream &input, bool &value) {
    std::string token;
    input >> token;
    if (token == "true" || token == "1") {
        value = true;
    } else if (token == "false" || token == "0") {
        value = false;
    } else {
        throw std::runtime_error("Expected true or false.");
    }
}

float read_material_number(std::istream &input) {
    float factor = 0;
    if (!(input >> factor)) {
        throw std::runtime_error("Expected a numeric material factor.");
    }
    return factor;
}

using MaterialImages = std::unordered_map<std::filesystem::path, std::shared_ptr<const assets::ImageAsset>>;
constexpr std::array<std::string_view, 3> address_names{"repeat", "clamp", "mirror"};

std::filesystem::path read_asset_path(std::istream &input, const std::filesystem::path &directory);

assets::TextureAddress read_address(std::istream &input) {
    std::string name;
    input >> name;
    const auto found = std::ranges::find(address_names, name);
    if (found == address_names.end()) {
        throw std::runtime_error("Expected repeat, clamp, or mirror texture addressing.");
    }
    return static_cast<assets::TextureAddress>(found - address_names.begin());
}

void read_texture_option(std::istream &input, SceneObject &object, MaterialProperty property,
                         const std::filesystem::path &directory, MaterialImages &images) {
    input >> std::ws;
    if (input.peek() != '"') {
        std::string mode;
        if (!(input >> mode) || mode != "none") {
            throw std::runtime_error("Expected a quoted texture path or none.");
        }
        material_detail::set_texture(object, property, {}, {});
        return;
    }
    const auto source = std::filesystem::weakly_canonical(read_asset_path(input, directory));
    const auto texcoord = read_unsigned(input, "Expected texture UV set 0 or 1.");
    if (texcoord > 1) {
        throw std::runtime_error("Expected texture UV set 0 or 1.");
    }
    const auto u = read_address(input);
    const auto v = read_address(input);
    auto [found, inserted] = images.try_emplace(source);
    if (inserted) {
        found->second = material_detail::load_image(source);
    }
    material_detail::set_texture(object, property, source,
                                 {found->second, static_cast<unsigned>(texcoord), u, v});
}

void read_object_options(std::istream &input, SceneObject &object, const std::filesystem::path &directory = {},
                         MaterialImages *images = nullptr) {
    using namespace material_detail;
    input >> std::ws;
    if (input.peek() == '"' && !(input >> std::quoted(object.name))) {
        throw std::runtime_error("Expected a closing quote for the object name.");
    }
    std::bitset<material_property_count> material_options;
    bool has_shadow_flag = false;
    bool has_basis = false;
    bool has_mesh_basis = false;
    const bool is_mesh = object.shape == Shape::Mesh;
    const bool local_light = is_local_light(object.shape);
    while (!at_end(input)) {
        std::string option;
        input >> option;
        const auto field = std::ranges::find(material_properties, option, &MaterialPropertyMetadata::name);
        if (option == "surface" && has_geometry(object.shape) && !is_mesh &&
            !material_options.test(index(MaterialProperty::Roughness)) &&
            !material_options.test(index(MaterialProperty::Metallic))) {
            set_value(object, MaterialProperty::Roughness, read_material_number(input));
            set_value(object, MaterialProperty::Metallic, read_material_number(input));
            material_options.set(index(MaterialProperty::Roughness)).set(index(MaterialProperty::Metallic));
        } else if (field != material_properties.end() && has_geometry(object.shape)) {
            const auto slot = static_cast<std::size_t>(field - material_properties.begin());
            const auto property = static_cast<MaterialProperty>(slot);
            if (material_options.test(slot) || (!is_mesh && property == MaterialProperty::BaseColor)) {
                throw std::runtime_error(std::format("Repeated material option '{}'.", option));
            }
            if (field->kind == MaterialPropertyKind::Texture) {
                if (!images) {
                    throw std::runtime_error(std::format("The mesh has no UVs for material option '{}'.", option));
                }
                read_texture_option(input, object, property, directory, *images);
            } else if (field->kind == MaterialPropertyKind::Color) {
                set_value(object, property, read_point(input));
            } else if (field->kind == MaterialPropertyKind::Toggle) {
                bool enabled = false;
                read_flag(input, enabled);
                set_value(object, property, enabled);
            } else {
                set_value(object, property, read_material_number(input));
            }
            material_options.set(slot);
        } else if (option == "shadows" && local_light && !has_shadow_flag) {
            read_flag(input, object.light.shadows);
            has_shadow_flag = true;
        } else if (option == "parent" && object.parent == 0) {
            object.parent = read_id(input);
        } else if (option == "basis" && !has_basis) {
            for (unsigned row = 0; row < 3; ++row) {
                const auto point = read_point(input);
                object.local_basis(row, 0) = point.x;
                object.local_basis(row, 1) = point.y;
                object.local_basis(row, 2) = point.z;
            }
            has_basis = true;
        } else if (option == "mesh_basis" && object.components.mesh_renderer && !has_mesh_basis) {
            for (unsigned row = 0; row < 3; ++row) {
                const auto point = read_point(input);
                object.mesh_basis(row, 0) = point.x;
                object.mesh_basis(row, 1) = point.y;
                object.mesh_basis(row, 2) = point.z;
            }
            has_mesh_basis = true;
        } else if (option == "id" && object.id == 0) {
            object.id = read_id(input);
            if (object.id == exhausted_entity_id) {
                throw std::runtime_error("Entity ID is reserved.");
            }
        } else {
            throw std::runtime_error(std::format("Unknown or repeated object option '{}'.", option));
        }
    }
}

assets::AssetId read_asset_id(std::istream &input) {
    std::string value;
    if (!(input >> value)) throw std::runtime_error("Expected an asset ID.");
    const auto id = assets::parse_asset_id(value);
    if (!id) throw std::runtime_error("Scene asset references cannot use the empty ID.");
    return id;
}

SceneObject read_native_mesh(std::istream &input, const std::filesystem::path &directory, MaterialImages &images) {
    SceneObject object;
    object.shape = Shape::Mesh;
    object.components.mesh_renderer = MeshRendererComponent{read_asset_id(input), {}};
    object.position = read_point(input);
    object.size = read_size(input);
    read_object_options(input, object, directory, &images);
    return object;
}

void read_component(std::istream &input, SceneObject &object, const std::filesystem::path &directory) {
    auto &parts = object.components;
    std::string kind;
    input >> kind;
    if (kind == "slot" && parts.mesh_renderer) {
        MaterialSlotOverride slot;
        if (!(input >> std::quoted(slot.slot))) throw std::runtime_error("Expected a material slot name.");
        slot.material = read_asset_id(input);
        parts.mesh_renderer->materials.push_back(std::move(slot));
    } else if (kind == "light" && !parts.light) {
        std::string type;
        input >> type;
        constexpr std::array<std::string_view, 3> types{"point", "spot", "directional"};
        const auto found = std::ranges::find(types, type);
        if (found == types.end()) throw std::runtime_error("Expected point, spot, or directional light.");
        auto &light = parts.light.emplace();
        light.kind = static_cast<LightKind>(found - types.begin());
        auto &values = light.properties;
        values.color = read_point(input);
        if (!(input >> values.intensity >> values.range)) throw std::runtime_error("Expected light intensity and range.");
        values.direction = read_point(input);
        if (!(input >> values.inner_degrees >> values.outer_degrees)) throw std::runtime_error("Expected light cone angles.");
        read_flag(input, values.shadows);
    } else if (kind == "camera" && !parts.camera) {
        auto &camera = parts.camera.emplace();
        camera.position = read_point(input);
        if (!(input >> camera.yaw >> camera.pitch >> camera.near_distance_m >> camera.far_distance_m >> camera.vertical_fov_degrees)) {
            throw std::runtime_error("Expected camera orientation, clipping distances, and vertical field of view.");
        }
    } else if (kind == "environment" && !parts.environment) {
        std::string source;
        input >> source;
        auto &environment = parts.environment.emplace();
        if (source == "texture") environment.texture = read_asset_id(input);
        else if (source == "file") environment.source = read_asset_path(input, directory);
        else if (source != "none") throw std::runtime_error("Expected texture, file, or none for the environment source.");
        if (!(input >> environment.strength >> environment.yaw_degrees)) throw std::runtime_error("Expected environment strength and yaw.");
    } else if (kind == "collider" && !parts.collider) {
        std::string shape;
        input >> shape;
        constexpr std::array<std::string_view, 3> types{"box", "sphere", "mesh"};
        const auto found = std::ranges::find(types, shape);
        if (found == types.end()) throw std::runtime_error("Expected box, sphere, or mesh collider.");
        auto &collider = parts.collider.emplace();
        collider.kind = static_cast<ColliderComponent::Kind>(found - types.begin());
        collider.dimensions_m = read_size(input);
        if (collider.kind == ColliderComponent::Kind::Mesh) collider.mesh = read_asset_id(input);
    } else if (kind == "script" && !parts.script) {
        parts.script = ScriptComponent{read_asset_path(input, directory)};
    } else {
        throw std::runtime_error(std::format("Unknown or repeated component '{}'.", kind));
    }
}

void read_directional_light(std::istream &input, SceneDocument &document) {
    document.direction_to_light = read_point(input);
    bool has_color = false;
    bool has_intensity = false;
    bool canonical_lux = false;
    float legacy_multiplier = 1;
    while (!at_end(input)) {
        std::string option;
        input >> option;
        if (option == "color" && !has_color) {
            document.directional_color = read_point(input);
            has_color = true;
        } else if ((option == "intensity" || option == "illuminance") && !has_intensity) {
            float intensity;
            if (!(input >> intensity) || !std::isfinite(intensity) || intensity < 0) {
                throw std::runtime_error("Directional light illuminance must be finite and nonnegative.");
            }
            canonical_lux = option == "illuminance";
            (canonical_lux ? document.directional_intensity : legacy_multiplier) = intensity;
            has_intensity = true;
        } else {
            throw std::runtime_error(std::format("Unexpected directional light option '{}'.", option));
        }
    }
    if (!canonical_lux) {
        document.directional_intensity = legacy_multiplier * rec709_luminance(document.directional_color);
    }
    validate_directional_light(document);
}

SceneObject read_local_light(std::istream &input, Shape shape) {
    SceneObject object;
    object.shape = shape;
    object.position = read_point(input);
    object.light.color = read_color(input);
    if (!(input >> object.light.intensity >> object.light.range)) {
        throw std::runtime_error("Expected a light intensity and range.");
    }
    if (shape == Shape::SpotLight) {
        object.light.direction = read_point(input);
        if (!(input >> object.light.inner_degrees >> object.light.outer_degrees)) {
            throw std::runtime_error("Expected inner and outer spotlight cone angles in degrees.");
        }
    }
    read_object_options(input, object);
    validate_local_light(shape, object.light);
    return object;
}

using MeshSources = std::unordered_map<std::filesystem::path, assets::GltfAsset>;

std::filesystem::path read_asset_path(std::istream &input, const std::filesystem::path &directory) {
    input >> std::ws;
    if (input.peek() != '"') {
        throw std::runtime_error("Expected a quoted asset path.");
    }
    std::string source_utf8;
    if (!(input >> std::quoted(source_utf8)) || source_utf8.empty() ||
        source_utf8.find('\0') != std::string::npos) {
        throw std::runtime_error("Expected a valid asset path.");
    }
    const std::filesystem::path relative(std::u8string_view(
        reinterpret_cast<const char8_t *>(source_utf8.data()), source_utf8.size()));
    return (directory / relative).lexically_normal();
}

SceneObject read_mesh_instance(std::istream &input, const std::filesystem::path &directory, MeshSources &sources,
                               MaterialImages &images) {
    SceneObject object;
    object.shape = Shape::Mesh;
    object.mesh_source = read_asset_path(input, directory);
    if (!is_gltf(object.mesh_source)) {
        throw std::runtime_error("A mesh must reference a .gltf or .glb source.");
    }
    auto index = read_unsigned(input, "Expected a nonnegative source mesh index.");
    std::string mesh_key;
    std::uint64_t primitive_key = 0;
    input >> std::ws;
    if (input.peek() == 'k') {
        std::string token;
        input >> token >> std::ws;
        if (token != "key" || input.peek() != '"' || !(input >> std::quoted(mesh_key)) || mesh_key.empty()) {
            throw std::runtime_error("Expected a quoted glTF mesh key.");
        }
        primitive_key = read_unsigned(input, "Expected a primitive index after the glTF mesh key.");
    }
    object.position = read_point(input);
    object.size = read_size(input);
    for (unsigned row = 0; row < 3; ++row) {
        const auto point = read_point(input);
        object.mesh_basis(row, 0) = point.x;
        object.mesh_basis(row, 1) = point.y;
        object.mesh_basis(row, 2) = point.z;
    }
    const float determinant = XMVectorGetX(XMMatrixDeterminant(mesh_transform(object)));
    if (!std::isfinite(determinant) || determinant == 0) {
        throw std::runtime_error("The mesh transform must be invertible.");
    }

    auto source = sources.find(object.mesh_source);
    if (source == sources.end()) {
        auto imported = assets::load_gltf(object.mesh_source);
        source = sources.emplace(object.mesh_source, std::move(imported)).first;
    }
    const auto &meshes = source->second.meshes;
    if (!mesh_key.empty()) {
        const auto matches = [&](const auto &mesh) {
            return mesh && mesh->source_name_unique && mesh->source_mesh_name == mesh_key &&
                   mesh->source_primitive_index == primitive_key;
        };
        if (index >= meshes.size() || !matches(meshes[static_cast<std::size_t>(index)])) {
            const auto match = std::ranges::find_if(meshes, matches);
            if (match == meshes.end()) {
                throw std::runtime_error(std::format("Mesh key '{}' is unavailable in its glTF source scene.", mesh_key));
            }
            index = static_cast<std::size_t>(match - meshes.begin());
        }
    } else if (index >= meshes.size() || !meshes[static_cast<std::size_t>(index)]) {
        throw std::runtime_error(std::format("Mesh {} is unavailable in its glTF source scene.", index));
    }
    object.mesh_index = static_cast<std::size_t>(index);
    object.mesh = meshes[object.mesh_index];
    object.material = object.mesh->material;
    read_object_options(input, object, directory, &images);
    return object;
}

Environment read_environment(std::istream &input, const std::filesystem::path &directory) {
    Environment environment;
    environment.source = read_asset_path(input, directory);
    if (!(input >> environment.strength >> environment.yaw_degrees)) {
        throw std::runtime_error("Expected environment strength and yaw in degrees.");
    }
    validate_environment(environment);
    return environment;
}

void aim_camera(Camera &camera, XMVECTOR target) {
    const auto direction = target - XMLoadFloat3(&camera.position);
    Point difference{};
    XMStoreFloat3(&difference, direction);
    const float extent = std::max({std::abs(difference.x), std::abs(difference.y), std::abs(difference.z)});
    if (!(extent > 0) || !std::isfinite(extent)) {
        throw std::runtime_error("Camera position and target must differ by a finite distance.");
    }
    Point unit{};
    XMStoreFloat3(&unit, XMVector3Normalize(direction / extent));
    camera.turn(std::atan2(unit.x, unit.z), std::asin(std::clamp(unit.y, -1.0f, 1.0f)));
}

SceneDocument import_scene(const std::filesystem::path &path) {
    const auto source = std::filesystem::weakly_canonical(std::filesystem::absolute(path));
    const auto imported = assets::load_gltf(source);
    SceneDocument document;
    document.objects.reserve(imported.instances.size());
    XMVECTOR minimum = XMVectorReplicate(std::numeric_limits<float>::infinity());
    XMVECTOR maximum = XMVectorReplicate(-std::numeric_limits<float>::infinity());
    for (const auto &instance : imported.instances) {
        SceneObject object;
        object.shape = Shape::Mesh;
        object.mesh = imported.meshes.at(instance.mesh);
        if (!object.mesh) {
            throw std::runtime_error("The glTF scene refers to an unavailable mesh.");
        }
        object.mesh_source = source;
        object.mesh_index = instance.mesh;
        object.material = object.mesh->material;
        object.name = instance.name;
        for (auto &character : object.name) {
            if (static_cast<unsigned char>(character) < 32) {
                character = ' ';
            }
        }
        object.id = allocate_entity_id(document);
        object.position = {instance.transform._41, instance.transform._42, instance.transform._43};
        object.mesh_basis = instance.transform;
        object.mesh_basis._41 = object.mesh_basis._42 = object.mesh_basis._43 = 0;
        const auto bounds = object_bounds(object);
        minimum = XMVectorMin(minimum, XMLoadFloat3(&bounds.min));
        maximum = XMVectorMax(maximum, XMLoadFloat3(&bounds.max));
        document.objects.push_back(std::move(object));
    }
    if (document.objects.empty()) {
        throw std::runtime_error("The selected glTF scene has no mesh instances.");
    }
    const auto center = minimum * 0.5f + maximum * 0.5f;
    Point half_extent{};
    XMStoreFloat3(&half_extent, maximum * 0.5f - minimum * 0.5f);
    const double radius = std::hypot(static_cast<double>(half_extent.x), static_cast<double>(half_extent.y),
                                     static_cast<double>(half_extent.z));
    const double distance = radius > 0 ? radius * 2.65 : 0.25;
    const double far = distance + radius * 2;
    if (!std::isfinite(far) || far > std::numeric_limits<float>::max()) {
        throw std::runtime_error("The glTF scene is too large to frame.");
    }
    const auto camera_offset = XMVector3Normalize(XMVectorSet(-0.28f, 0.18f, -1, 0));
    XMStoreFloat3(&document.camera.position, center + camera_offset * static_cast<float>(distance));
    if (distance < 0.25 || far > Camera::far_clip) {
        document.camera.near_distance_m = static_cast<float>(
            std::max(static_cast<double>(std::numeric_limits<float>::min()), distance * 0.001));
        document.camera.far_distance_m = static_cast<float>(far);
        validate_camera_clip(document.camera);
    }
    aim_camera(document.camera, center);
    return document;
}

bool has_direction(Point direction) {
    const auto length_sq = XMVectorGetX(XMVector3LengthSq(XMLoadFloat3(&direction)));
    return std::isfinite(length_sq) && length_sq >= 0.000001f;
}

void validate_render_number(const RenderNumber &number, float value) {
    if (!std::isfinite(value) || value < number.minimum || value > number.maximum) {
        throw std::runtime_error(std::format("{} must be between {} and {}.", number.name, number.minimum, number.maximum));
    }
}

void read_render_settings(std::istream &input, RenderSettings &settings) {
    std::unordered_set<std::string> names;
    while (!at_end(input)) {
        std::string name;
        input >> name;
        if (!names.insert(name).second) {
            throw std::runtime_error(std::format("Render setting '{}' appears twice.", name));
        }
        if (name == "shadow_technique") {
            constexpr auto message = "Shadow technique must be between 0 and 3.";
            const auto value = read_unsigned(input, message);
            if (value > RenderSettings::max_shadow_technique) {
                throw std::runtime_error(message);
            }
            settings.shadow_technique = static_cast<unsigned>(value);
        } else if (name == "ambient_occlusion") {
            read_flag(input, settings.ambient_occlusion);
        } else if (name == "ray_ambient_occlusion") {
            read_flag(input, settings.ray_ambient_occlusion);
        } else if (name == "screen_reflections") {
            read_flag(input, settings.screen_reflections);
        } else if (name == "hybrid_reflections") {
            read_flag(input, settings.hybrid_reflections);
        } else if (name == "temporal_antialiasing") {
            read_flag(input, settings.temporal_antialiasing);
        } else if (name == "diffuse_probes") {
            read_flag(input, settings.diffuse_probes);
        } else if (name == "gpu_frustum_culling") {
            read_flag(input, settings.gpu_frustum_culling);
        } else if (name == "reference_samples" || name == "reference_bounces") {
            const auto count = read_unsigned(input, "Expected a positive integer for the path reference.");
            const bool samples = name == "reference_samples";
            const auto limit = samples ? RenderSettings::max_reference_samples : RenderSettings::max_reference_bounces;
            if (count == 0 || count > limit) {
                throw std::runtime_error(std::format("{} must be between 1 and {}.", name, limit));
            }
            (samples ? settings.reference_samples : settings.reference_bounces) = static_cast<unsigned>(count);
        } else {
            const auto number = std::ranges::find(render_numbers, name, &RenderNumber::name);
            if (number == std::end(render_numbers)) {
                throw std::runtime_error(std::format("Unknown render setting '{}'.", name));
            }
            float value = 0;
            if (!(input >> value)) {
                throw std::runtime_error(std::format("Expected a value for '{}'.", name));
            }
            validate_render_number(*number, value);
            settings.*number->member = value;
        }
    }
}

void assign_legacy_ids(SceneDocument &document, const std::unordered_set<EntityId> &explicit_ids) {
    EntityId candidate = 1;
    EntityId highest = 0;
    for (auto &object : document.objects) {
        if (object.id == 0) {
            while (explicit_ids.contains(candidate)) {
                ++candidate;
            }
            if (candidate == exhausted_entity_id) {
                throw std::runtime_error("The scene has exhausted its entity IDs.");
            }
            object.id = candidate++;
        }
        highest = std::max(highest, object.id);
    }
    document.next_entity_id = std::max(document.next_entity_id, highest + 1);
}

void write_point(std::ostream &target, Point value) {
    target << value.x << ' ' << value.y << ' ' << value.z;
}

void write_asset_path(std::ostream &target, const std::filesystem::path &file, const std::filesystem::path &directory) {
    auto source = std::filesystem::absolute(file).lexically_normal();
    if (!directory.empty()) {
        const auto relative = source.lexically_relative(directory);
        if (!relative.empty()) {
            source = relative;
        }
    }
    const auto path = source.generic_u8string();
    target << std::quoted(std::string_view(reinterpret_cast<const char *>(path.data()), path.size()));
}

void write_material_options(std::ostream &target, const SceneObject &object,
                            const std::filesystem::path &directory) {
    using namespace material_detail;
    const auto first = object.mesh || object.components.mesh_renderer ? 0 : index(MaterialProperty::Emission);
    for (auto slot = first; slot < material_property_count; ++slot) {
        const auto property = static_cast<MaterialProperty>(slot);
        if (!material_overridden(object, property)) {
            continue;
        }
        target << "   " << material_properties[slot].name << ' ';
        if (is_texture(property)) {
            const auto &binding = material_texture(object, property);
            if (binding.image) {
                const auto &source = material_texture_source(object, property);
                if (source.empty()) {
                    throw std::runtime_error("An authored material texture needs a file path to save the scene.");
                }
                write_asset_path(target, source, directory);
                target << ' ' << binding.texcoord << ' ' << address_names.at(static_cast<unsigned>(binding.address_u)) <<
                          ' ' << address_names.at(static_cast<unsigned>(binding.address_v));
            } else {
                target << "none";
            }
        } else if (const auto parameter = material_property_value(object, property); std::holds_alternative<Point>(parameter)) {
            write_point(target, std::get<Point>(parameter));
        } else if (const auto *enabled = std::get_if<bool>(&parameter)) {
            target << (*enabled ? "true" : "false");
        } else {
            target << std::get<float>(parameter);
        }
    }
}

void write_object_transform_options(std::ostream &target, const SceneObject &object) {
    if (object.parent != 0) {
        target << "   parent " << object.parent;
    }
    if (!XMMatrixIsIdentity(XMLoadFloat4x4(&object.local_basis))) {
        target << "   basis";
        for (unsigned row = 0; row < 3; ++row) {
            target << ' ';
            write_point(target, {object.local_basis(row, 0), object.local_basis(row, 1), object.local_basis(row, 2)});
        }
    }
    target << "   id " << object.id << '\n';
}

void write_mesh_instance(std::ostream &target, const SceneObject &object, const std::filesystem::path &directory) {
    if (object.components.mesh_renderer) {
        target << "native_mesh " << assets::asset_id_string(object.components.mesh_renderer->mesh) << "   ";
        write_point(target, object.position);
        target << "   ";
        write_point(target, object.size);
        if (!object.name.empty()) target << "   " << std::quoted(object.name);
        if (!XMMatrixIsIdentity(XMLoadFloat4x4(&object.mesh_basis))) {
            target << "   mesh_basis";
            for (unsigned row = 0; row < 3; ++row) {
                target << ' ';
                write_point(target, {object.mesh_basis(row, 0), object.mesh_basis(row, 1), object.mesh_basis(row, 2)});
            }
        }
        write_material_options(target, object, directory);
        write_object_transform_options(target, object);
        return;
    }
    target << "mesh ";
    write_asset_path(target, object.mesh_source, directory);
    target << ' ' << object.mesh_index;
    if (object.mesh->source_name_unique) {
        target << " key " << std::quoted(object.mesh->source_mesh_name) << ' ' << object.mesh->source_primitive_index;
    }
    target << "   ";
    write_point(target, object.position);
    target << "   ";
    write_point(target, object.size);
    for (unsigned row = 0; row < 3; ++row) {
        target << "   ";
        write_point(target, {object.mesh_basis(row, 0), object.mesh_basis(row, 1), object.mesh_basis(row, 2)});
    }
    if (!object.name.empty()) {
        target << "   " << std::quoted(object.name);
    }
    write_material_options(target, object, directory);
    write_object_transform_options(target, object);
}

void write_components(std::ostream &target, const SceneObject &object, const std::filesystem::path &directory) {
    const auto prefix = [&]() -> std::ostream & { return target << "component " << object.id << ' '; };
    const auto &parts = object.components;
    if (parts.mesh_renderer) {
        for (const auto &slot : parts.mesh_renderer->materials) {
            prefix() << "slot " << std::quoted(slot.slot) << ' ' << assets::asset_id_string(slot.material) << '\n';
        }
    }
    if (parts.light) {
        constexpr std::array types{"point", "spot", "directional"};
        const auto &light = parts.light->properties;
        prefix() << "light " << types.at(static_cast<unsigned>(parts.light->kind)) << ' ';
        write_point(target, light.color);
        target << ' ' << light.intensity << ' ' << light.range << ' ';
        write_point(target, light.direction);
        target << ' ' << light.inner_degrees << ' ' << light.outer_degrees << ' ' << (light.shadows ? "true" : "false") << '\n';
    }
    if (parts.camera) {
        const auto &camera = *parts.camera;
        prefix() << "camera ";
        write_point(target, camera.position);
        target << ' ' << camera.yaw << ' ' << camera.pitch << ' ' << camera.near_distance_m << ' ' << camera.far_distance_m
               << ' ' << camera.vertical_fov_degrees << '\n';
    }
    if (parts.environment) {
        const auto &environment = *parts.environment;
        prefix() << "environment ";
        if (environment.texture) target << "texture " << assets::asset_id_string(environment.texture);
        else if (environment.source.empty()) target << "none";
        else {
            target << "file ";
            write_asset_path(target, environment.source, directory);
        }
        target << ' ' << environment.strength << ' ' << environment.yaw_degrees << '\n';
    }
    if (parts.collider) {
        constexpr std::array types{"box", "sphere", "mesh"};
        const auto &collider = *parts.collider;
        prefix() << "collider " << types.at(static_cast<unsigned>(collider.kind)) << ' ';
        write_point(target, collider.dimensions_m);
        if (collider.kind == ColliderComponent::Kind::Mesh) target << ' ' << assets::asset_id_string(collider.mesh);
        target << '\n';
    }
    if (parts.script) {
        prefix() << "script ";
        write_asset_path(target, parts.script->source, directory);
        target << '\n';
    }
}

void write_local_light(std::ostream &target, const SceneObject &object) {
    target << (object.shape == Shape::PointLight ? "point_light " : "spot_light ");
    write_point(target, object.position);
    target << "   ";
    write_point(target, object.light.color);
    target << "   " << object.light.intensity << ' ' << object.light.range;
    if (object.shape == Shape::SpotLight) {
        target << "   ";
        write_point(target, object.light.direction);
        target << "   " << object.light.inner_degrees << ' ' << object.light.outer_degrees;
    }
    if (!object.name.empty()) {
        target << "   " << std::quoted(object.name);
    }
    if (!object.light.shadows) {
        target << "   shadows false";
    }
    write_object_transform_options(target, object);
}

void validate_document_metadata(const SceneDocument &document) {
    validate_camera_clip(document.camera);
    validate_directional_light(document);
    validate_environment(document.environment);
    validate_components(document);
    std::unordered_set<EntityId> ids;
    for (const auto &object : document.objects) {
        if (object.id == 0 || object.id >= document.next_entity_id || !ids.insert(object.id).second) {
            throw std::runtime_error("Scene object IDs must be unique, positive, and less than the next entity ID.");
        }
        if (object.shape == Shape::Mesh && !object.components.mesh_renderer && (!object.mesh || !is_gltf(object.mesh_source))) {
            throw std::runtime_error("A mesh instance needs a glTF source reference.");
        }
        if (is_local_light(object.shape)) {
            validate_local_light(object.shape, object.light);
        }
    }
    if (document.next_entity_id == 0) {
        throw std::runtime_error("Expected a positive next entity ID.");
    }
    static_cast<void>(SceneTransforms(document));
    if (document.render_settings.shadow_technique > RenderSettings::max_shadow_technique) {
        throw std::runtime_error("Shadow technique must be between 0 and 3.");
    }
    if (document.render_settings.reference_samples == 0 ||
        document.render_settings.reference_samples > RenderSettings::max_reference_samples ||
        document.render_settings.reference_bounces == 0 ||
        document.render_settings.reference_bounces > RenderSettings::max_reference_bounces) {
        throw std::runtime_error("Path reference settings are outside their supported ranges.");
    }
    for (const auto &number : render_numbers) {
        validate_render_number(number, document.render_settings.*number.member);
    }
}

std::wstring normalized_extension(const std::filesystem::path &path) {
    auto extension = path.extension().wstring();
    std::ranges::transform(extension, extension.begin(),
                           [](wchar_t character) { return static_cast<wchar_t>(std::towlower(character)); });
    return extension;
}

void validate_project(const Project &project) {
    const auto supported = [](const std::filesystem::path &path) {
        const auto extension = normalized_extension(path);
        return extension == L".scene" || extension == L".gltf" || extension == L".glb";
    };
    if (!supported(project.startup_scene)) {
        throw std::runtime_error("A project needs a .scene, .gltf, or .glb startup scene.");
    }
    if (!std::ranges::all_of(project.scenes, supported)) {
        throw std::runtime_error("Project scenes must use .scene, .gltf, or .glb.");
    }
    std::unordered_set<std::filesystem::path> members;
    for (const auto &scene : project.scenes) {
        if (!members.insert(std::filesystem::absolute(scene).lexically_normal()).second) {
            throw std::runtime_error("The project lists this scene twice.");
        }
    }
    if (std::ranges::any_of(project.name, [](char character) { return static_cast<unsigned char>(character) < 32; })) {
        throw std::runtime_error("The project name must fit on one line.");
    }
}
} // namespace

DirectX::XMVECTOR Camera::forward() const {
    const float horizontal = std::cos(pitch);
    return XMVectorSet(std::sin(yaw) * horizontal, std::sin(pitch), std::cos(yaw) * horizontal, 0);
}

DirectX::XMMATRIX Camera::view() const {
    return XMMatrixLookToLH(XMLoadFloat3(&position), forward(), XMVectorSet(0, 1, 0, 0));
}

DirectX::XMMATRIX Camera::projection(float aspect) const {
    float sine, cosine;
    XMScalarSinCos(&sine, &cosine, XMConvertToRadians(vertical_fov_degrees * .5f));
    const float height = cosine / sine;
    const float depth = far_distance_m / (far_distance_m - near_distance_m);
    return XMMatrixSet(height / aspect, 0, 0, 0,
                       0, height, 0, 0,
                       0, 0, depth, 1,
                       0, 0, -near_distance_m * depth, 0);
}

void Camera::move(float forward_distance, float right_distance, float up_distance) {
    const auto right = XMVectorSet(std::cos(yaw), 0, -std::sin(yaw), 0);
    const auto offset = forward() * forward_distance + right * right_distance +
                        XMVectorSet(0, up_distance, 0, 0);
    XMStoreFloat3(&position, XMLoadFloat3(&position) + offset);
}

void Camera::turn(float yaw_delta, float pitch_delta) {
    yaw = std::remainder(yaw + yaw_delta, XM_2PI);
    pitch = std::clamp(pitch + pitch_delta, -1.55f, 1.55f);
}

EntityId allocate_entity_id(SceneDocument &document) {
    if (document.next_entity_id == 0 || document.next_entity_id == exhausted_entity_id) {
        throw std::runtime_error("The scene has exhausted its entity IDs.");
    }
    return document.next_entity_id++;
}

void validate_camera_clip(const Camera &camera) {
    if (!std::isfinite(camera.near_distance_m) || !std::isfinite(camera.far_distance_m) ||
        camera.near_distance_m < std::numeric_limits<float>::min() || camera.far_distance_m <= camera.near_distance_m) {
        throw std::runtime_error("Camera clipping needs a positive near distance and a farther finite far distance.");
    }
    if (!std::isfinite(camera.vertical_fov_degrees) || camera.vertical_fov_degrees <= 1 || camera.vertical_fov_degrees >= 179) {
        throw std::runtime_error("Camera field of view must be between 1 and 179 degrees.");
    }
    const auto depth = camera.far_distance_m / (camera.far_distance_m - camera.near_distance_m);
    if (!std::isfinite(depth * camera.near_distance_m)) {
        throw std::runtime_error("The camera clipping range is too large to project.");
    }
}

void validate_directional_light(const SceneDocument &document) {
    if (!has_direction(document.direction_to_light)) {
        throw std::runtime_error("The directional light needs a finite, nonzero direction.");
    }
    const auto &[red, green, blue] = document.directional_color;
    const float intensity = document.directional_intensity;
    if (!std::isfinite(intensity) || intensity < 0) {
        throw std::runtime_error("Directional light illuminance must be finite and nonnegative.");
    }
    for (const auto channel : {red, green, blue}) {
        if (!std::isfinite(channel) || channel < 0) {
            throw std::runtime_error("Directional light RGB must be finite and nonnegative.");
        }
    }
    const float luminance = rec709_luminance(document.directional_color);
    if (intensity > 0 && luminance == 0) {
        throw std::runtime_error("A directional light needs a nonzero color at positive illuminance.");
    }
    if (luminance > 0 && static_cast<double>(std::max({red, green, blue})) / luminance * intensity >
        std::numeric_limits<float>::max()) {
        throw std::runtime_error("Directional light radiance exceeds the supported float range.");
    }
}

void validate_local_light(Shape shape, const LocalLight &light) {
    const auto &[red, green, blue] = light.color;
    for (const auto channel : {red, green, blue}) {
        if (!std::isfinite(channel) || channel < 0 || channel > 1) {
            throw std::runtime_error("Local light RGB must be between 0 and 1.");
        }
    }
    if (!std::isfinite(light.intensity) || light.intensity < 0 || !std::isfinite(light.range) || light.range <= 0) {
        throw std::runtime_error("Light intensity must be nonnegative and range must be positive.");
    }
    if (shape == Shape::SpotLight) {
        if (!has_direction(light.direction)) {
            throw std::runtime_error("The spotlight needs a finite, nonzero direction.");
        }
        if (!(light.inner_degrees >= 0 && light.inner_degrees < light.outer_degrees && light.outer_degrees < 90)) {
            throw std::runtime_error("Spotlight angles must satisfy 0 <= inner < outer < 90 degrees.");
        }
    }
}

void validate_environment(const Environment &environment) {
    if (environment.texture && !environment.source.empty()) {
        throw std::runtime_error("Choose a project environment texture or an HDR file.");
    }
    if (!environment.source.empty() && normalized_extension(environment.source) != L".hdr") {
        throw std::runtime_error("Choose a Radiance .hdr environment.");
    }
    if (!std::isfinite(environment.strength) || environment.strength < 0) {
        throw std::runtime_error("Environment strength must be finite and nonnegative.");
    }
    if (!std::isfinite(environment.yaw_degrees)) {
        throw std::runtime_error("Environment yaw must be finite.");
    }
}

bool is_gltf(const std::filesystem::path &path) {
    const auto extension = normalized_extension(path);
    return extension == L".gltf" || extension == L".glb";
}

bool is_project(const std::filesystem::path &path) {
    return normalized_extension(path) == L".tajsproject";
}

Project read_project(const std::filesystem::path &path) try {
    std::ifstream source(path);
    if (!source) {
        throw std::runtime_error("Could not open the TajsEngine project.");
    }
    const auto directory = std::filesystem::absolute(path).parent_path().lexically_normal();
    bool has_header = false;
    bool has_name = false;
    Project project;
    std::string line;
    unsigned line_number = 0;
    while (std::getline(source, line)) {
        if (++line_number == 1 && line.starts_with("\xEF\xBB\xBF")) {
            line.erase(0, 3);
        }
        std::istringstream input(line);
        input.imbue(std::locale::classic());
        std::string kind;
        if (!(input >> kind) || kind.starts_with('#')) {
            continue;
        }
        try {
            if (!has_header) {
                constexpr auto message = "Expected a 'tajs_project 4' header.";
                if (kind != "tajs_project" || read_unsigned(input, message) != 4) {
                    throw std::runtime_error(message);
                }
                has_header = true;
            } else if (kind == "name" && !has_name) {
                input >> std::ws;
                if (input.peek() != '"' || !(input >> std::quoted(project.name))) {
                    throw std::runtime_error("Expected a quoted project name.");
                }
                has_name = true;
            } else if (kind == "startup_scene" && project.startup_scene.empty()) {
                project.startup_scene = read_asset_path(input, directory);
            } else if (kind == "scene") {
                project.scenes.push_back(read_asset_path(input, directory));
            } else if (kind == "asset_database" && project.native_database.empty()) {
                project.native_database = read_asset_path(input, directory);
            } else {
                throw std::runtime_error("Unknown or repeated project statement.");
            }
            if (!at_end(input)) {
                throw std::runtime_error("Unexpected values at end of line.");
            }
        } catch (const std::runtime_error &error) {
            throw std::runtime_error(std::format("Project line {}: {}", line_number, error.what()));
        }
    }
    if (source.bad()) {
        throw std::runtime_error("Could not finish reading the TajsEngine project.");
    }
    if (!has_header) {
        throw std::runtime_error("Expected a TajsEngine project header.");
    }
    validate_project(project);
    if (std::ranges::find(project.scenes, project.startup_scene) == project.scenes.end()) {
        project.scenes.insert(project.scenes.begin(), project.startup_scene);
    }
    core::log_path(core::LogLevel::Info, "scene", "Opened project", path);
    return project;
} catch (const std::exception &error) {
    core::log_path(core::LogLevel::Error, "scene", "Could not open project", path, error.what());
    throw;
}

void write_project(std::ostream &target, const Project &project, const std::filesystem::path &destination) {
    validate_project(project);
    const auto directory = std::filesystem::absolute(destination).parent_path().lexically_normal();
    target << "tajs_project 4\n";
    if (!project.name.empty()) {
        target << "name " << std::quoted(project.name) << '\n';
    }
    target << "startup_scene ";
    write_asset_path(target, project.startup_scene, directory);
    target << '\n';
    for (const auto &scene : project.scenes) {
        target << "scene ";
        write_asset_path(target, scene, directory);
        target << '\n';
    }
    if (!project.native_database.empty()) {
        target << "asset_database ";
        write_asset_path(target, project.native_database, directory);
        target << '\n';
    }
}

void validate_scene_metadata(const SceneDocument &document) { validate_document_metadata(document); }

SceneDocument parse_scene(std::istream &source, const std::filesystem::path &location,
                          const assets::AssetDatabase *database, bool resolve_assets) {
    SceneDocument document;
    const auto directory = location.empty() ? std::filesystem::path{} : std::filesystem::absolute(location).parent_path();
    MeshSources mesh_sources;
    MaterialImages material_images;
    bool has_camera = false;
    bool has_light = false;
    bool has_environment = false;
    bool has_render_settings = false;
    bool has_next_id = false;
    std::unordered_set<EntityId> explicit_ids;
    std::unordered_map<EntityId, std::size_t> component_entities;
    std::string line;
    unsigned line_number = 0;
    while (std::getline(source, line)) {
        if (++line_number == 1 && line.starts_with("\xEF\xBB\xBF")) {
            line.erase(0, 3);
        }
        std::istringstream input(line);
        input.imbue(std::locale::classic());
        std::string kind;
        if (!(input >> kind) || kind.starts_with('#')) {
            continue;
        }
        try {
            if (kind == "camera") {
                if (has_camera) {
                    throw std::runtime_error("A scene has one default camera.");
                }
                document.camera.position = read_point(input);
                const Point target = read_point(input);
                aim_camera(document.camera, XMLoadFloat3(&target));
                bool has_clip = false;
                bool has_fov = false;
                while (!at_end(input)) {
                    std::string option;
                    input >> option;
                    if (option == "clip" && !has_clip && input >> document.camera.near_distance_m >> document.camera.far_distance_m) {
                        has_clip = true;
                    } else if (option == "fov" && !has_fov && input >> document.camera.vertical_fov_degrees) {
                        has_fov = true;
                    } else {
                        throw std::runtime_error("Expected camera clip distances in meters or vertical field of view in degrees.");
                    }
                }
                validate_camera_clip(document.camera);
                has_camera = true;
            } else if (kind == "light") {
                if (has_light) {
                    throw std::runtime_error("A scene has one directional light.");
                }
                read_directional_light(input, document);
                has_light = true;
            } else if (kind == "environment" && !has_environment) {
                document.environment = read_environment(input, directory);
                has_environment = true;
            } else if (kind == "environment_texture" && !has_environment) {
                document.environment.texture = read_asset_id(input);
                if (!(input >> document.environment.strength >> document.environment.yaw_degrees)) {
                    throw std::runtime_error("Expected native environment strength and yaw.");
                }
                validate_environment(document.environment);
                has_environment = true;
            } else if (kind == "asset_database" && document.asset_database.empty()) {
                document.asset_database = read_asset_path(input, directory);
            } else if (kind == "active_camera" && !document.active_camera) {
                document.active_camera = read_id(input);
            } else if (kind == "active_environment" && !document.active_environment) {
                document.active_environment = read_id(input);
            } else if (kind == "active_sun" && !document.active_sun) {
                document.active_sun = read_id(input);
            } else if (kind == "component") {
                const auto owner = component_entities.find(read_id(input));
                if (owner == component_entities.end()) throw std::runtime_error("A component must follow an entity with an explicit ID.");
                read_component(input, document.objects[owner->second], directory);
            } else if (kind == "render" && !has_render_settings) {
                read_render_settings(input, document.render_settings);
                has_render_settings = true;
            } else if (kind == "next_id" && !has_next_id) {
                document.next_entity_id = read_id(input);
                has_next_id = true;
            } else if (kind == "box" || kind == "column" || kind == "mesh" || kind == "native_mesh" || kind == "point_light" ||
                       kind == "spot_light" || kind == "group") {
                SceneObject object;
                if (kind == "mesh") {
                    object = read_mesh_instance(input, directory, mesh_sources, material_images);
                } else if (kind == "native_mesh") {
                    object = read_native_mesh(input, directory, material_images);
                } else if (kind == "point_light" || kind == "spot_light") {
                    object = read_local_light(input, kind == "point_light" ? Shape::PointLight : Shape::SpotLight);
                } else if (kind == "group") {
                    object.shape = Shape::Group;
                    object.position = read_point(input);
                    read_object_options(input, object);
                } else {
                    object.position = read_point(input);
                    if (kind == "box") {
                        object.size = read_size(input);
                    } else {
                        object.shape = Shape::Column;
                        float radius = 0;
                        float height = 0;
                        if (!(input >> radius >> height) || !std::isfinite(radius) || !std::isfinite(height) ||
                            radius <= 0 || height <= 0) {
                            throw std::runtime_error("Column radius and height must be finite and positive.");
                        }
                        object.size = {radius, height, radius};
                    }
                    object.material.base_color = read_color(input);
                    read_object_options(input, object, directory, &material_images);
                }
                if (object.id != 0 && !explicit_ids.insert(object.id).second) {
                    throw std::runtime_error(std::format("Duplicate entity ID {}.", object.id));
                }
                if (object.id) component_entities.emplace(object.id, document.objects.size());
                document.objects.push_back(std::move(object));
            } else {
                throw std::runtime_error("Unknown or repeated scene statement.");
            }
            if (!at_end(input)) {
                throw std::runtime_error("Unexpected values at end of line.");
            }
        } catch (const std::exception &error) {
            throw std::runtime_error(std::format("Scene line {}: {}", line_number, error.what()));
        }
    }
    if (source.bad()) {
        throw std::runtime_error("Could not finish reading the scene.");
    }
    if (!has_camera || !has_light) {
        throw std::runtime_error("A scene needs a camera and a light.");
    }
    for (const auto &object : document.objects) {
        if (object.parent != 0 && !explicit_ids.contains(object.parent)) {
            throw std::runtime_error(std::format("Parent entity {} needs an explicit ID in the scene.", object.parent));
        }
    }
    assign_legacy_ids(document, explicit_ids);
    try {
        validate_document_metadata(document);
        if (resolve_assets && !scene_asset_references(document).empty()) {
            if (database) {
                resolve_scene_assets(document, *database);
            } else if (!document.asset_database.empty()) {
                resolve_scene_assets(document, assets::load_asset_database(document.asset_database));
            } else {
                throw std::runtime_error("The scene references native assets and needs its project asset database.");
            }
        }
    } catch (const std::invalid_argument &error) {
        throw std::runtime_error(error.what());
    }
    return document;
}

namespace {
SceneDocument load_scene(const std::filesystem::path &path, const assets::AssetDatabase *database) try {
    if (is_native_project(path) || is_native_level(path)) return read_native_scene(path);
    if (is_project(path)) {
        const auto project = read_project(path);
        if (!database && !project.native_database.empty()) {
            const auto native = assets::load_asset_database(project.native_database);
            auto document = load_scene(project.startup_scene, &native);
            if (document.asset_database.empty()) document.asset_database = project.native_database;
            return document;
        }
        auto document = load_scene(project.startup_scene, database);
        if (document.asset_database.empty()) document.asset_database = project.native_database;
        return document;
    }
    if (is_gltf(path)) {
        auto document = import_scene(path);
        core::log_path(core::LogLevel::Info, "scene", "Opened glTF scene", path);
        return document;
    }
    std::ifstream source(path);
    if (!source) throw std::runtime_error("Could not open the scene file.");
    auto document = parse_scene(source, path, database);
    core::log_path(core::LogLevel::Info, "scene", "Opened scene", path);
    return document;
} catch (const std::exception &error) {
    core::log_path(core::LogLevel::Error, "scene", "Could not open scene", path, error.what());
    throw;
}
} // namespace

SceneDocument read_scene(const std::filesystem::path &path) { return load_scene(path, nullptr); }

SceneDocument read_scene(const std::filesystem::path &path, const assets::AssetDatabase &assets) {
    return load_scene(path, &assets);
}

void write_scene(std::ostream &target, const SceneDocument &document, const std::filesystem::path &destination) {
    validate_document_metadata(document);
    const auto directory = destination.empty() ? std::filesystem::path{} :
                           std::filesystem::absolute(destination).parent_path().lexically_normal();
    target.imbue(std::locale::classic());
    target << std::setprecision(std::numeric_limits<float>::max_digits10) << "camera ";
    write_point(target, document.camera.position);
    target << "   ";
    Point look_target;
    XMStoreFloat3(&look_target, XMLoadFloat3(&document.camera.position) + document.camera.forward());
    write_point(target, look_target);
    if (document.camera.near_distance_m != Camera::near_clip || document.camera.far_distance_m != Camera::far_clip) {
        target << "   clip " << document.camera.near_distance_m << ' ' << document.camera.far_distance_m;
    }
    if (document.camera.vertical_fov_degrees != Camera::default_vertical_fov_degrees) {
        target << "   fov " << document.camera.vertical_fov_degrees;
    }
    target << "\nlight ";
    write_point(target, document.direction_to_light);
    if (document.directional_color.x != default_directional_color.x ||
        document.directional_color.y != default_directional_color.y ||
        document.directional_color.z != default_directional_color.z) {
        target << " color ";
        write_point(target, document.directional_color);
    }
    target << " illuminance " << document.directional_intensity;
    if (document.environment.texture) {
        target << "\nenvironment_texture " << assets::asset_id_string(document.environment.texture) << ' '
               << document.environment.strength << ' ' << document.environment.yaw_degrees;
    } else if (!document.environment.source.empty()) {
        target << "\nenvironment ";
        write_asset_path(target, document.environment.source, directory);
        target << "   " << document.environment.strength << ' ' << document.environment.yaw_degrees;
    }
    if (!document.asset_database.empty()) {
        target << "\nasset_database ";
        write_asset_path(target, document.asset_database, directory);
    }
    if (document.active_camera) target << "\nactive_camera " << document.active_camera;
    if (document.active_environment) target << "\nactive_environment " << document.active_environment;
    if (document.active_sun) target << "\nactive_sun " << document.active_sun;

    const auto &settings = document.render_settings;
    target << "\nrender shadow_technique " << settings.shadow_technique
           << " ambient_occlusion " << (settings.ambient_occlusion ? "true" : "false")
           << " screen_reflections " << (settings.screen_reflections ? "true" : "false");
    constexpr RenderSettings defaults{};
    for (const auto &number : render_numbers) {
        if (!number.omit_default || settings.*number.member != defaults.*number.member) {
            target << ' ' << number.name << ' ' << settings.*number.member;
        }
    }
    if (!settings.gpu_frustum_culling) {
        target << " gpu_frustum_culling false";
    }
    if (settings.ray_ambient_occlusion) {
        target << " ray_ambient_occlusion true";
    }
    if (settings.hybrid_reflections) {
        target << " hybrid_reflections true";
    }
    if (settings.temporal_antialiasing) {
        target << " temporal_antialiasing true";
    }
    if (settings.diffuse_probes) {
        target << " diffuse_probes true";
    }
    if (settings.reference_samples != RenderSettings::default_reference_samples) {
        target << " reference_samples " << settings.reference_samples;
    }
    if (settings.reference_bounces != RenderSettings::default_reference_bounces) {
        target << " reference_bounces " << settings.reference_bounces;
    }
    target << "\nnext_id " << document.next_entity_id << "\n\n";

    for (const auto &object : document.objects) {
        if (object.shape == Shape::Mesh) {
            write_mesh_instance(target, object, directory);
            write_components(target, object, directory);
            continue;
        }
        if (is_local_light(object.shape)) {
            write_local_light(target, object);
            write_components(target, object, directory);
            continue;
        }
        if (object.shape == Shape::Group) {
            target << "group ";
            write_point(target, object.position);
            if (!object.name.empty()) {
                target << "   " << std::quoted(object.name);
            }
            write_object_transform_options(target, object);
            write_components(target, object, directory);
            continue;
        }
        target << (object.shape == Shape::Box ? "box " : "column ");
        write_point(target, object.position);
        target << "   ";
        if (object.shape == Shape::Box) {
            write_point(target, object.size);
        } else {
            target << object.size.x << ' ' << object.size.y;
        }
        target << "   ";
        write_point(target, object.material.base_color);
        if (!object.name.empty()) {
            target << "   " << std::quoted(object.name);
        }
        if (object.material.roughness != assets::SurfaceMaterial{}.roughness || object.material.metallic != 0) {
            target << "   surface " << object.material.roughness << ' ' << object.material.metallic;
        }
        write_material_options(target, object, directory);
        write_object_transform_options(target, object);
        write_components(target, object, directory);
    }
}

void save_project_file(const std::filesystem::path &path, const Project &project) {
    if (!is_project(path)) {
        throw std::runtime_error("Save projects with a .tajsproject extension.");
    }
    platform::write_atomic_file(path, [&](std::ostream &target) {
        write_project(target, project, path);
    });
}

void save_scene_file(const std::filesystem::path &path, const SceneDocument &document) {
    if (normalized_extension(path) != L".scene") {
        throw std::runtime_error("Save scenes with a .scene extension.");
    }
    platform::write_atomic_file(path, [&](std::ostream &target) {
        write_scene(target, document, path);
    });
}

} // namespace tajs::scene
