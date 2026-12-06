#include "engine/scene/component_edit.h"

#include <algorithm>
#include <stdexcept>

namespace tajs::scene {
namespace {
LightKind light_kind(ComponentKind kind) {
    switch (kind) {
        case ComponentKind::PointLight:
            return LightKind::Point;
        case ComponentKind::SpotLight:
            return LightKind::Spot;
        case ComponentKind::DirectionalLight:
            return LightKind::Directional;
        default:
            throw std::invalid_argument("Expected a Light component kind.");
    }
}

template <class Component> void edit_slot(std::optional<Component>& slot, EntityId* active, EntityId entity, ComponentOperation operation) {
    if (operation == ComponentOperation::Remove) {
        slot.reset();
        if (active != nullptr && *active == entity) {
            *active = 0U;
        }
    } else {
        if (!slot || active == nullptr) {
            throw std::invalid_argument("Attach the component before making it active.");
        }
        *active = entity;
    }
}
} // namespace

bool has_component(EntityComponents const& parts, ComponentFamily family) {
    switch (family) {
        case ComponentFamily::StaticMesh:
            return parts.static_mesh.has_value();
        case ComponentFamily::Light:
            return parts.light.has_value();
        case ComponentFamily::Camera:
            return parts.camera.has_value();
        case ComponentFamily::Environment:
            return parts.environment.has_value();
        case ComponentFamily::Collider:
            return parts.collider.has_value();
        case ComponentFamily::Script:
            return parts.script.has_value();
    }
    throw std::invalid_argument("Unknown component family.");
}

void attach_component(EntityComponents& parts, ComponentKind kind, assets::AssetId reference, std::filesystem::path const& source) {
    auto const family = component_descriptor(kind).family;
    if (has_component(parts, family)) {
        throw std::invalid_argument("The entity already has this component.");
    }
    switch (family) {
        case ComponentFamily::StaticMesh:
            if (!reference) {
                throw std::invalid_argument("Attaching a Static Mesh component requires a Static Mesh asset.");
            }
            parts.static_mesh = StaticMeshComponent{.mesh = reference};
            break;
        case ComponentFamily::Light: {
            auto const      type = light_kind(kind);
            LightProperties properties;
            if (type == LightKind::Directional) {
                properties.intensity = default_directional_intensity;
            }
            parts.light = LightComponent{type, properties};
            break;
        }
        case ComponentFamily::Camera:
            parts.camera.emplace();
            break;
        case ComponentFamily::Environment:
            parts.environment.emplace();
            break;
        case ComponentFamily::Collider:
            parts.collider.emplace();
            break;
        case ComponentFamily::Script:
            if (source.empty()) {
                throw std::invalid_argument("Attaching a script requires an authored source path.");
            }
            parts.script = ScriptComponent{std::filesystem::absolute(source).lexically_normal()};
            break;
    }
}

void edit_entity_component(LevelDocument& document, EntityId const entity, ComponentOperation operation, std::string_view const kind,
                           assets::AssetId const reference, std::filesystem::path const& source) {
    auto const found = std::ranges::find(document.objects, entity, &SceneObject::id);
    if (found == document.objects.end() || entity == 0U) {
        throw std::invalid_argument("Select a scene entity.");
    }
    auto const descriptor = std::ranges::find(component_descriptors, kind, &ComponentDescriptor::key);
    if (descriptor == component_descriptors.end()) {
        throw std::invalid_argument("Unknown entity component.");
    }
    auto& parts = found->components;
    if (operation == ComponentOperation::Attach) {
        attach_component(parts, descriptor->kind, reference, source);
        return;
    }
    if (operation == ComponentOperation::Activate && !descriptor->can_activate) {
        throw std::invalid_argument("This component has no active Level slot.");
    }
    switch (descriptor->family) {
        case ComponentFamily::StaticMesh:
            edit_slot(parts.static_mesh, nullptr, entity, operation);
            break;
        case ComponentFamily::Light:
            if (operation == ComponentOperation::Activate && (!parts.light || parts.light->kind != LightKind::Directional)) {
                throw std::invalid_argument("Only an attached directional light can be the Level sun.");
            }
            edit_slot(parts.light, &document.active_sun, entity, operation);
            break;
        case ComponentFamily::Camera:
            edit_slot(parts.camera, &document.active_camera, entity, operation);
            break;
        case ComponentFamily::Environment:
            edit_slot(parts.environment, &document.active_environment, entity, operation);
            break;
        case ComponentFamily::Collider:
            edit_slot(parts.collider, nullptr, entity, operation);
            break;
        case ComponentFamily::Script:
            edit_slot(parts.script, nullptr, entity, operation);
            break;
    }
}
} // namespace tajs::scene
