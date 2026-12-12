#pragma once

#include "engine/scene/document.h"

#include <array>
#include <string_view>

namespace tajs::scene {
enum class ComponentOperation { Attach, Remove, Activate };
enum class ComponentKind {
    StaticMesh,
    PointLight,
    SpotLight,
    DirectionalLight,
    Camera,
    Environment,
    Collider,
    Script,
    AnimationPlayer,
    AnimationNode,
    Terrain
};
enum class ComponentFamily { StaticMesh, Light, Camera, Environment, Collider, Script, AnimationPlayer, AnimationNode, Terrain };

struct ComponentDescriptor {
    ComponentKind    kind;
    ComponentFamily  family;
    std::string_view key;
    std::string_view label;
    bool             can_activate = false;
};

inline constexpr std::array component_descriptors{
    ComponentDescriptor{ComponentKind::StaticMesh, ComponentFamily::StaticMesh, "static-mesh", "Static Mesh Component"},
    ComponentDescriptor{ComponentKind::PointLight, ComponentFamily::Light, "point-light", "Point Light"},
    ComponentDescriptor{ComponentKind::SpotLight, ComponentFamily::Light, "spot-light", "Spot Light"},
    ComponentDescriptor{ComponentKind::DirectionalLight, ComponentFamily::Light, "directional-light", "Directional Light", true},
    ComponentDescriptor{ComponentKind::Camera, ComponentFamily::Camera, "camera", "Camera", true},
    ComponentDescriptor{ComponentKind::Environment, ComponentFamily::Environment, "environment", "Environment", true},
    ComponentDescriptor{ComponentKind::Collider, ComponentFamily::Collider, "collider", "Collider"},
    ComponentDescriptor{ComponentKind::Script, ComponentFamily::Script, "script", "Script Reference"},
    ComponentDescriptor{ComponentKind::AnimationPlayer, ComponentFamily::AnimationPlayer, "animation-player", "Animation Player"},
    ComponentDescriptor{ComponentKind::AnimationNode, ComponentFamily::AnimationNode, "animation-node", "Animation Node"},
    ComponentDescriptor{ComponentKind::Terrain, ComponentFamily::Terrain, "terrain", "Terrain"},
};

constexpr ComponentDescriptor const& component_descriptor(ComponentKind kind) {
    return component_descriptors.at(static_cast<unsigned>(kind));
}

bool has_component(EntityComponents const& parts, ComponentFamily family);
void attach_component(EntityComponents& parts, ComponentKind kind, assets::AssetId reference = {},
                      std::filesystem::path const& source = {});

// Replace one attached component, preserving the entity and its Level roles.
// A null snapshot restores defaults while retaining required resource bindings.
void set_component_values(EntityWorld& graph, EntityId entity, std::string_view kind, EntityComponents const* snapshot);
void edit_entity_component(EntityWorld& graph, EntityId entity, ComponentOperation operation, std::string_view kind,
                           assets::AssetId reference = {}, std::filesystem::path const& source = {});
void edit_entity_component(LevelDocument& document, EntityId entity, ComponentOperation operation, std::string_view kind,
                           assets::AssetId reference = {}, std::filesystem::path const& source = {});
} // namespace tajs::scene
