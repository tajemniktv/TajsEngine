#include "engine/scene/component_edit.h"
#include "engine/scene/procedural_authoring.h"

#include <algorithm>
#include <stdexcept>

namespace tajs::scene {
namespace {
template <class Function> decltype(auto) visit_component(ComponentFamily family, Function&& visit) {
    switch (family) {
#define TAJS_VISIT_COMPONENT(Symbol, Type, Field, Key, Label, Policy) \
        case ComponentFamily::Symbol: \
            return visit(&EntityComponents::Field);
        TAJS_SCENE_COMPONENTS(TAJS_VISIT_COMPONENT)
#undef TAJS_VISIT_COMPONENT
    }
    throw std::invalid_argument("Unknown component family.");
}

ComponentDescriptor const* find_descriptor(std::string_view key) {
    auto const found = std::ranges::find(component_descriptors, key, &ComponentDescriptor::key);
    return found == component_descriptors.end() ? nullptr : &*found;
}

template <class Component> bool matches(Component const* component, ComponentDescriptor const& descriptor) {
    if constexpr (std::is_same_v<Component, LightComponent>) {
        return component && component->kind == descriptor.light_kind;
    }
    return component != nullptr;
}

void check_attach(ComponentFamily family, bool attached, bool has_mesh, bool has_terrain) {
    if (attached) {
        throw std::invalid_argument("The entity already has this component.");
    }
    if (family == ComponentFamily::StaticMesh && has_terrain) {
        throw std::invalid_argument("Remove the Terrain component before attaching a Static Mesh component.");
    }
    if (family == ComponentFamily::Terrain && has_mesh) {
        throw std::invalid_argument("Remove the Static Mesh component before attaching terrain.");
    }
}

template <class Component>
Component component_defaults(ComponentDescriptor const& descriptor, assets::AssetId reference = {},
                             std::filesystem::path const& source = {}) {
    if constexpr (std::is_same_v<Component, StaticMeshComponent>) {
        if (!reference) {
            throw std::invalid_argument("Attaching a Static Mesh component requires a Static Mesh asset.");
        }
        return StaticMeshComponent{.mesh = reference};
    } else if constexpr (std::is_same_v<Component, LightComponent>) {
        auto const      kind = descriptor.light_kind.value();
        LightProperties properties;
        if (kind == LightKind::Directional) {
            properties.intensity = default_directional_intensity;
        }
        return LightComponent{kind, properties};
    } else if constexpr (std::is_same_v<Component, CameraComponent>) {
        return CameraComponent{.inherit_clipping = true};
    } else if constexpr (std::is_same_v<Component, Environment>) {
        return Environment{.texture = {}, .sky_clock = SkyClock{}, .source = EnvironmentSource::ProceduralAtmosphere};
    } else if constexpr (std::is_same_v<Component, ScriptComponent>) {
        if (source.empty()) {
            throw std::invalid_argument("Attaching a script requires an authored source path.");
        }
        return ScriptComponent{std::filesystem::absolute(source).lexically_normal()};
    } else if constexpr (std::is_same_v<Component, AnimationPlayerComponent>) {
        if (!reference) {
            throw std::invalid_argument("An Animation Player requires an Animation Set asset.");
        }
        return AnimationPlayerComponent{.source = reference};
    } else if constexpr (std::is_same_v<Component, TerrainComponent>) {
        return TerrainComponent{.surface = {.mesh = reference},
                                .local = reference ? nullptr : std::make_shared<assets::StaticMeshAsset const>(create_terrain_data())};
    } else {
        return Component{};
    }
}

template <class Component>
Component replacement_values(ComponentDescriptor const& descriptor, Component const& current, Component const* snapshot) {
    if constexpr (std::is_same_v<Component, TerrainComponent>) {
        auto next = current;
        next.surface.visible = !snapshot || snapshot->surface.visible;
        next.surface.casts_shadows = !snapshot || snapshot->surface.casts_shadows;
        next.surface.collision_enabled = !snapshot || snapshot->surface.collision_enabled;
        next.surface.materials = snapshot ? snapshot->surface.materials : std::vector<MaterialSlotOverride>{};
        return next;
    } else if constexpr (std::is_same_v<Component, StaticMeshComponent>) {
        auto next = snapshot ? *snapshot : component_defaults<Component>(descriptor, current.mesh);
        next.terrain_region = current.terrain_region;
        next.anchor_height_m = current.anchor_height_m;
        return next;
    } else {
        if (snapshot) {
            return *snapshot;
        }
        if constexpr (std::is_same_v<Component, AnimationPlayerComponent>) {
            return component_defaults<Component>(descriptor, current.source);
        } else if constexpr (std::is_same_v<Component, ScriptComponent>) {
            return component_defaults<Component>(descriptor, {}, current.source);
        } else {
            return component_defaults<Component>(descriptor);
        }
    }
}

template <class Component>
void publish_component(EntityWorld& graph, EntityId entity, std::optional<Component> EntityComponents::* member, Component value) {
    EntityComponents candidate;
    (candidate.*member).emplace(std::move(value));
    validate_authored_component(graph, entity, candidate);
    auto const* current = graph.try_get<Component>(entity);
    if (!current || *current != *(candidate.*member)) {
        graph.set<Component>(entity, std::move(*(candidate.*member)));
    }
}
} // namespace

bool has_component(EntityComponents const& parts, ComponentFamily family) {
    return visit_component(family, [&](auto member) { return (parts.*member).has_value(); });
}

bool has_component(EntityComponents const& parts, ComponentDescriptor const& descriptor) {
    return visit_component(descriptor.family, [&](auto member) {
        auto const& value = parts.*member;
        return matches(value ? &*value : nullptr, descriptor);
    });
}

void attach_component(EntityComponents& parts, ComponentKind kind, assets::AssetId reference, std::filesystem::path const& source) {
    auto const& descriptor = component_descriptor(kind);
    visit_component(descriptor.family, [&]<class Component>(std::optional<Component> EntityComponents::* member) {
        auto& slot = parts.*member;
        check_attach(descriptor.family, slot.has_value(), parts.static_mesh.has_value(), parts.terrain.has_value());
        slot.emplace(component_defaults<Component>(descriptor, reference, source));
    });
}

std::optional<ComponentValues> copy_component_values(EntityComponents const& parts, ComponentKind kind) {
    auto const& descriptor = component_descriptor(kind);
    return visit_component(descriptor.family, [&](auto member) -> std::optional<ComponentValues> {
        auto const& value = parts.*member;
        if (!matches(value ? &*value : nullptr, descriptor)) {
            return std::nullopt;
        }
        return ComponentValues{kind, *value};
    });
}

void set_component_values(EntityWorld& graph, EntityId entity, std::string_view kind, ComponentValues const* snapshot) {
    auto const* descriptor = find_descriptor(kind);
    if (!graph.contains(entity) || !descriptor) {
        throw std::invalid_argument("Select an entity and component.");
    }
    if (snapshot && snapshot->kind != descriptor->kind) {
        throw std::invalid_argument("Component types do not match.");
    }
    visit_component(descriptor->family, [&]<class Component>(std::optional<Component> EntityComponents::* member) {
        auto const* current = graph.try_get<Component>(entity);
        auto const* copied = snapshot ? std::get_if<Component>(&snapshot->value) : nullptr;
        if (!matches(current, *descriptor) || (snapshot && !matches(copied, *descriptor))) {
            throw std::invalid_argument("Component types do not match.");
        }
        publish_component(graph, entity, member, replacement_values(*descriptor, *current, copied));
    });
}

namespace {
void edit_graph_component(EntityWorld& graph, SceneDocument* scene, EntityId entity, ComponentOperation operation, std::string_view kind,
                          assets::AssetId reference, std::filesystem::path const& source) {
    if (!graph.contains(entity)) {
        throw std::invalid_argument("Select an entity.");
    }
    auto const* descriptor = find_descriptor(kind);
    if (!descriptor) {
        throw std::invalid_argument("Unknown entity component.");
    }
    auto* active_slot = scene && descriptor->active_slot ? &(scene->*descriptor->active_slot) : nullptr;
    // Removing a Light clears the Scene sun regardless of the variant used by the command.
    auto* removal_slot = scene && descriptor->family == ComponentFamily::Light ? &scene->active_sun : active_slot;
    visit_component(descriptor->family, [&]<class Component>(std::optional<Component> EntityComponents::* member) {
        switch (operation) {
            case ComponentOperation::Attach:
                if constexpr (std::is_same_v<Component, Environment>) {
                    if (active_slot && *active_slot) {
                        throw std::invalid_argument(
                            "This Scene already has an environment. Edit its Environment component or remove it first.");
                    }
                }
                check_attach(descriptor->family, graph.has<Component>(entity), graph.has<StaticMeshComponent>(entity),
                             graph.has<TerrainComponent>(entity));
                publish_component(graph, entity, member, component_defaults<Component>(*descriptor, reference, source));
                if constexpr (std::is_same_v<Component, Environment>) {
                    if (active_slot) {
                        *active_slot = entity;
                    }
                }
                break;
            case ComponentOperation::Remove:
                if constexpr (std::is_same_v<Component, DataLayerComponent>) {
                    require_unreferenced_layer(graph, entity);
                }
                graph.remove<Component>(entity);
                if (removal_slot && *removal_slot == entity) {
                    *removal_slot = 0U;
                }
                break;
            case ComponentOperation::Activate:
                if (!active_slot) {
                    throw std::invalid_argument("This component has no active Scene slot.");
                }
                if (!matches(graph.try_get<Component>(entity), *descriptor)) {
                    if constexpr (std::is_same_v<Component, LightComponent>) {
                        throw std::invalid_argument("Only an attached directional light can be the Scene sun.");
                    }
                    throw std::invalid_argument("Attach the component before making it active.");
                }
                *active_slot = entity;
                break;
        }
    });
}
} // namespace

void edit_entity_component(EntityWorld& graph, EntityId entity, ComponentOperation operation, std::string_view kind,
                           assets::AssetId reference, std::filesystem::path const& source) {
    edit_graph_component(graph, nullptr, entity, operation, kind, reference, source);
}

void edit_entity_component(SceneDocument& document, EntityId entity, ComponentOperation operation, std::string_view kind,
                           assets::AssetId reference, std::filesystem::path const& source) {
    edit_graph_component(document, &document, entity, operation, kind, reference, source);
}
} // namespace tajs::scene
