#include "engine/scene/authoring.h"

#include "engine/scene/material_properties.h"
#include "engine/scene/units.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <stdexcept>

namespace tajs::scene {
namespace {

SceneObject &find_entity(SceneDocument &document, EntityId entity) {
    const auto found = std::ranges::find(document.objects, entity, &SceneObject::id);
    if (entity == 0 || found == document.objects.end()) {
        throw std::invalid_argument("The scene has no entity with the requested ID.");
    }
    return *found;
}

float &axis(DirectX::XMFLOAT3 &vector, unsigned component) {
    switch (component) {
        case 0: return vector.x;
        case 1: return vector.y;
        case 2: return vector.z;
        default: throw std::invalid_argument("This property has three components.");
    }
}

float number(std::string_view text) {
    constexpr std::string_view whitespace = " \t\r\n";
    const auto first = text.find_first_not_of(whitespace);
    if (first == text.npos) {
        throw std::invalid_argument("Enter a number for this property.");
    }
    text = text.substr(first, text.find_last_not_of(whitespace) - first + 1);
    if (text.starts_with('+') && text.size() > 1 && text[1] != '-') {
        text.remove_prefix(1);
    }
    const auto end = text.data() + text.size();
    float result;
    const auto [parsed, error] = std::from_chars(text.data(), end, result);
    if (error != std::errc{} || parsed != end || !std::isfinite(result)) {
        throw std::invalid_argument("Enter a finite number for this property.");
    }
    return result;
}

float material_number(const MaterialPropertyMetadata &metadata, std::string_view value) {
    return metadata.unit == MaterialPropertyUnit::Meters ? parse_distance_meters(value) : number(value);
}

DirectX::XMFLOAT3 color(std::string_view value) {
    const auto first = value.find(',');
    const auto second = first == value.npos ? value.npos : value.find(',', first + 1);
    if (second == value.npos || value.find(',', second + 1) != value.npos) {
        throw std::invalid_argument("Enter three linear RGB channels separated by commas.");
    }
    return {number(value.substr(0, first)), number(value.substr(first + 1, second - first - 1)),
            number(value.substr(second + 1))};
}

bool set_material_text(SceneDocument &document, EntityId entity, MaterialProperty property, std::string_view value) {
    if (material_property_metadata(property).kind == MaterialPropertyKind::Texture) {
        return set_material_texture(document, entity, property,
                                    std::filesystem::path(std::u8string(value.begin(), value.end())));
    }
    return set_material_property(document, entity, property, parse_material_parameter(property, value));
}

} // namespace

MaterialValue parse_material_parameter(MaterialProperty property, std::string_view value) {
    const auto &metadata = material_property_metadata(property);
    switch (metadata.kind) {
        case MaterialPropertyKind::Number:
            return material_number(metadata, value);
        case MaterialPropertyKind::Color:
            return color(value);
        case MaterialPropertyKind::Toggle:
            if (value != "true" && value != "false") {
                throw std::invalid_argument("Enter true or false for this property.");
            }
            return value == "true";
        case MaterialPropertyKind::Texture:
            throw std::invalid_argument("Select a texture binding for this property.");
    }
    throw std::invalid_argument("Unknown material property type.");
}

bool set_entity_name(SceneDocument &document, EntityId entity, std::string_view name) {
    if (name.find_first_of("\r\n") != name.npos || name.find('\0') != name.npos) {
        throw std::invalid_argument("An entity name must fit on one line.");
    }
    auto &current = find_entity(document, entity).name;
    if (current == name) {
        return false;
    }
    current = name;
    return true;
}

bool set_local_position_component(SceneDocument &document, EntityId entity, unsigned component, std::string_view distance) {
    const auto position = parse_distance_meters(distance);
    auto &current = axis(find_entity(document, entity).position, component);
    if (current == position) {
        return false;
    }
    current = position;
    return true;
}

bool set_material_component(SceneDocument &document, EntityId entity, MaterialProperty property, unsigned component,
                            std::string_view text) {
    const auto &metadata = material_property_metadata(property);
    if (metadata.kind != MaterialPropertyKind::Color &&
        (metadata.kind != MaterialPropertyKind::Number || component != 0)) {
        throw std::invalid_argument("This material property has no editable numeric component at that index.");
    }
    const auto &object = find_entity(document, entity);
    auto value = material_property_value(object, property);
    auto &current = metadata.kind == MaterialPropertyKind::Color ? axis(std::get<DirectX::XMFLOAT3>(value), component)
                                                               : std::get<float>(value);
    const auto next = material_number(metadata, text);
    if (current == next) {
        return false;
    }
    current = next;
    return set_material_property(document, entity, property, value);
}

bool apply_property_edit(SceneDocument &document, const PropertyEdit &edit) {
    const auto mesh_property = std::ranges::find(static_mesh_properties, edit.property, &StaticMeshProperty::key);
    if (mesh_property != static_mesh_properties.end()) {
        auto &mesh = find_entity(document, edit.entity).components.mesh_renderer;
        if (!mesh) throw std::invalid_argument("Select an entity with a Static Mesh Component.");
        if (edit.value && *edit.value != "true" && *edit.value != "false") {
            throw std::invalid_argument("Enter true or false for this property.");
        }
        const bool requested = edit.value ? *edit.value == "true" : mesh_property->default_value;
        auto &current = (*mesh).*mesh_property->field;
        if (current == requested) return false;
        current = requested;
        return true;
    }
    constexpr std::string_view material_prefix = "material.";
    if (edit.property.starts_with(material_prefix)) {
        const auto key = std::string_view(edit.property).substr(material_prefix.size());
        const auto found = std::ranges::find(material_properties, key, &MaterialPropertyMetadata::name);
        if (found != material_properties.end()) {
            const auto property = static_cast<MaterialProperty>(found - material_properties.begin());
            return edit.value ? set_material_text(document, edit.entity, property, *edit.value)
                              : reset_material_property(document, edit.entity, property);
        }
    } else if (edit.value) {
        if (edit.property == "name") {
            return set_entity_name(document, edit.entity, *edit.value);
        }
        const auto component = std::ranges::find(local_position_properties, edit.property);
        if (component != local_position_properties.end()) {
            return set_local_position_component(document, edit.entity,
                static_cast<unsigned>(component - local_position_properties.begin()), *edit.value);
        }
    }
    throw std::invalid_argument(std::format("Unsupported property {} '{}'.", edit.value ? "edit for" : "reset for",
                                            edit.property));
}

} // namespace tajs::scene
