#pragma once

#include "engine/scene/document.h"

#include <optional>
#include <string>
#include <string_view>

namespace tajs::scene {

// Stable, host-independent request. An omitted value restores a material property.
struct PropertyEdit {
    EntityId entity;
    std::string property;
    std::optional<std::string> value;
};

inline constexpr std::array<std::string_view, 3> local_position_properties{
    "transform.position.x", "transform.position.y", "transform.position.z"
};

bool apply_property_edit(SceneDocument &document, const PropertyEdit &edit);
MaterialValue parse_material_parameter(MaterialProperty property, std::string_view value);
bool set_entity_name(SceneDocument &document, EntityId entity, std::string_view name);
bool set_local_position_component(SceneDocument &document, EntityId entity, unsigned component, std::string_view distance);
bool set_material_component(SceneDocument &document, EntityId entity, MaterialProperty property, unsigned component,
                            std::string_view value);

} // namespace tajs::scene
