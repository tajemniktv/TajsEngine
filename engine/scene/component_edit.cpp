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

template <class Component> void edit_slot(EntityWorld& world, EntityId* active, EntityId entity, ComponentOperation operation) {
    if (operation == ComponentOperation::Remove) {
        world.remove<Component>(entity);
        if (active != nullptr && *active == entity) {
            *active = 0U;
        }
    } else {
        if (!world.try_get<Component>(entity) || active == nullptr) {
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
        case ComponentFamily::AnimationPlayer:
            return parts.animation_player.has_value();
        case ComponentFamily::AnimationNode:
            return parts.animation_node.has_value();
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
        case ComponentFamily::AnimationPlayer:
            if (!reference) {
                throw std::invalid_argument("An Animation Player requires an Animation Set asset.");
            }
            parts.animation_player = AnimationPlayerComponent{.source = reference};
            break;
        case ComponentFamily::AnimationNode:
            parts.animation_node.emplace();
            break;
    }
}

namespace {
void edit_graph_component(EntityWorld& document, LevelDocument* level, EntityId const entity, ComponentOperation operation,
                          std::string_view const kind, assets::AssetId const reference, std::filesystem::path const& source) {
    if (!document.contains(entity)) {
        throw std::invalid_argument("Select an entity.");
    }
    auto const descriptor = std::ranges::find(component_descriptors, kind, &ComponentDescriptor::key);
    if (descriptor == component_descriptors.end()) {
        throw std::invalid_argument("Unknown entity component.");
    }
    if (operation == ComponentOperation::Attach) {
        auto parts = document.record(entity).components;
        attach_component(parts, descriptor->kind, reference, source);
        switch (descriptor->family) {
            case ComponentFamily::StaticMesh:
                document.set<StaticMeshComponent>(entity, std::move(*parts.static_mesh));
                break;
            case ComponentFamily::Light:
                document.set<LightComponent>(entity, std::move(*parts.light));
                break;
            case ComponentFamily::Camera:
                document.set<CameraComponent>(entity, std::move(*parts.camera));
                break;
            case ComponentFamily::Environment:
                document.set<Environment>(entity, std::move(*parts.environment));
                break;
            case ComponentFamily::Collider:
                document.set<ColliderComponent>(entity, std::move(*parts.collider));
                break;
            case ComponentFamily::Script:
                document.set<ScriptComponent>(entity, std::move(*parts.script));
                break;
            case ComponentFamily::AnimationPlayer:
                document.set<AnimationPlayerComponent>(entity, std::move(*parts.animation_player));
                break;
            case ComponentFamily::AnimationNode:
                document.set<AnimationNodeComponent>(entity, std::move(*parts.animation_node));
                break;
        }
        return;
    }
    if (operation == ComponentOperation::Activate && (!descriptor->can_activate || level == nullptr)) {
        throw std::invalid_argument("This component has no active Level slot.");
    }
    switch (descriptor->family) {
        case ComponentFamily::StaticMesh:
            edit_slot<StaticMeshComponent>(document, nullptr, entity, operation);
            break;
        case ComponentFamily::Light:
            if (auto const* light = document.try_get<LightComponent>(entity);
                operation == ComponentOperation::Activate && (!light || light->kind != LightKind::Directional)) {
                throw std::invalid_argument("Only an attached directional light can be the Level sun.");
            }
            edit_slot<LightComponent>(document, level ? &level->active_sun : nullptr, entity, operation);
            break;
        case ComponentFamily::Camera:
            edit_slot<CameraComponent>(document, level ? &level->active_camera : nullptr, entity, operation);
            break;
        case ComponentFamily::Environment:
            edit_slot<Environment>(document, level ? &level->active_environment : nullptr, entity, operation);
            break;
        case ComponentFamily::Collider:
            edit_slot<ColliderComponent>(document, nullptr, entity, operation);
            break;
        case ComponentFamily::Script:
            edit_slot<ScriptComponent>(document, nullptr, entity, operation);
            break;
        case ComponentFamily::AnimationPlayer:
            edit_slot<AnimationPlayerComponent>(document, nullptr, entity, operation);
            break;
        case ComponentFamily::AnimationNode:
            edit_slot<AnimationNodeComponent>(document, nullptr, entity, operation);
            break;
    }
}
} // namespace

void edit_entity_component(EntityWorld& graph, EntityId entity, ComponentOperation operation, std::string_view kind,
                           assets::AssetId reference, std::filesystem::path const& source) {
    edit_graph_component(graph, nullptr, entity, operation, kind, reference, source);
}

void edit_entity_component(LevelDocument& document, EntityId entity, ComponentOperation operation, std::string_view kind,
                           assets::AssetId reference, std::filesystem::path const& source) {
    edit_graph_component(document, &document, entity, operation, kind, reference, source);
}
} // namespace tajs::scene
