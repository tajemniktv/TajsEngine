#pragma once

#include "engine/scene/document.h"

#include <array>
#include <string_view>
#include <type_traits>
#include <variant>

namespace tajs::scene {
enum class ComponentOperation { Attach, Remove, Activate };

#define TAJS_COMPONENT_FAMILY(Symbol, Type, Field, Key, Label, Policy) Symbol,
enum class ComponentFamily { TAJS_SCENE_COMPONENTS(TAJS_COMPONENT_FAMILY) };
#undef TAJS_COMPONENT_FAMILY

// An authored type normally supplies one command. Light shares one pool across three command variants.
#define TAJS_EDIT_COMMAND_Standard(X, Symbol, Type, Field, Key, Label) \
    X(Symbol, Symbol, Type, Key, Label, {}, nullptr, true)
#define TAJS_EDIT_COMMAND_Active(X, Symbol, Type, Field, Key, Label) \
    X(Symbol, Symbol, Type, Key, Label, {}, &SceneDocument::active_##Field, true)
#define TAJS_EDIT_COMMAND_Light(X, Symbol, Type, Field, Key, Label) \
    X(PointLight, Symbol, Type, "point-light", "Point Light", LightKind::Point, nullptr, true) \
    X(SpotLight, Symbol, Type, "spot-light", "Spot Light", LightKind::Spot, nullptr, true) \
    X(AreaLight, Symbol, Type, "area-light", "Area Light", LightKind::Area, nullptr, true) \
    X(DirectionalLight, Symbol, Type, "directional-light", "Directional Light", LightKind::Directional, nullptr, true)
#define TAJS_EDIT_COMMAND_Hidden(X, Symbol, Type, Field, Key, Label)
#define TAJS_EDIT_COMMAND_Test(X, Symbol, Type, Field, Key, Label) \
    X(Symbol, Symbol, Type, Key, Label, {}, nullptr, false)

#define TAJS_COMPONENT_KIND_VALUE(Kind, Family, Type, Key, Label, Light, Active, Visible) Kind,
#define TAJS_COMPONENT_KINDS(Symbol, Type, Field, Key, Label, Policy) \
    TAJS_EDIT_COMMAND_##Policy(TAJS_COMPONENT_KIND_VALUE, Symbol, Type, Field, Key, Label)
enum class ComponentKind { TAJS_SCENE_COMPONENTS(TAJS_COMPONENT_KINDS) };
#undef TAJS_COMPONENT_KINDS
#undef TAJS_COMPONENT_KIND_VALUE

struct ComponentDescriptor {
    ComponentKind            kind;
    ComponentFamily          family;
    std::string_view         key;
    std::string_view         label;
    std::optional<LightKind> light_kind{};
    EntityId SceneDocument::* active_slot = nullptr;
    bool                      can_reset = true;
    bool                      show_in_inspector = true;
};

#define TAJS_COMPONENT_DESCRIPTOR_VALUE(Kind, Family, Type, Key, Label, Light, Active, Visible) \
    ComponentDescriptor{ComponentKind::Kind, ComponentFamily::Family, Key, Label, Light, Active, \
                        !std::is_same_v<Type, ScriptComponent>, Visible},
#define TAJS_COMPONENT_DESCRIPTORS(Symbol, Type, Field, Key, Label, Policy) \
    TAJS_EDIT_COMMAND_##Policy(TAJS_COMPONENT_DESCRIPTOR_VALUE, Symbol, Type, Field, Key, Label)
inline constexpr std::array component_descriptors{TAJS_SCENE_COMPONENTS(TAJS_COMPONENT_DESCRIPTORS)};
#undef TAJS_COMPONENT_DESCRIPTORS
#undef TAJS_COMPONENT_DESCRIPTOR_VALUE
#undef TAJS_EDIT_COMMAND_Test
#undef TAJS_EDIT_COMMAND_Hidden
#undef TAJS_EDIT_COMMAND_Light
#undef TAJS_EDIT_COMMAND_Active
#undef TAJS_EDIT_COMMAND_Standard

constexpr ComponentDescriptor const& component_descriptor(ComponentKind kind) {
    return component_descriptors.at(static_cast<unsigned>(kind));
}

struct ComponentValues {
    ComponentKind kind;
#define TAJS_COMPONENT_VALUE_TYPE(Symbol, Type, Field, Key, Label, Policy) , Type
    std::variant<std::monostate TAJS_SCENE_COMPONENTS(TAJS_COMPONENT_VALUE_TYPE)> value;
#undef TAJS_COMPONENT_VALUE_TYPE
};

bool has_component(EntityComponents const& parts, ComponentFamily family);
bool has_component(EntityComponents const& parts, ComponentDescriptor const& descriptor);
void attach_component(EntityComponents& parts, ComponentKind kind, assets::AssetId reference = {},
                      std::filesystem::path const& source = {});
std::optional<ComponentValues> copy_component_values(EntityComponents const& parts, ComponentKind kind);

// Replace one attached component, preserving the entity and its Scene roles.
// A null snapshot restores defaults while retaining required resource bindings.
void set_component_values(EntityWorld& graph, EntityId entity, std::string_view kind, ComponentValues const* snapshot);
void edit_entity_component(EntityWorld& graph, EntityId entity, ComponentOperation operation, std::string_view kind,
                           assets::AssetId reference = {}, std::filesystem::path const& source = {});
void edit_entity_component(SceneDocument& document, EntityId entity, ComponentOperation operation, std::string_view kind,
                           assets::AssetId reference = {}, std::filesystem::path const& source = {});
} // namespace tajs::scene
