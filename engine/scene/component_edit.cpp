#include "engine/scene/component_edit.h"

#include <algorithm>
#include <stdexcept>

namespace tajs::scene {
namespace {

template<class Component>
void apply(std::optional<Component> &value, ComponentOperation operation, Component initial) {
    if (operation == ComponentOperation::Remove) value.reset();
    else if (operation == ComponentOperation::Attach) value = std::move(initial);
    else if (!value) throw std::invalid_argument("Attach the component before making it active.");
}

void update_selection(EntityId &active, EntityId entity, ComponentOperation operation) {
    if (operation == ComponentOperation::Activate) active = entity;
    else if (operation == ComponentOperation::Remove && active == entity) active = 0;
}

} // namespace

void edit_entity_component(SceneDocument &document, EntityId entity, ComponentOperation operation, std::string_view kind,
                           assets::AssetId reference, const std::filesystem::path &source) {
    const auto found = std::ranges::find(document.objects, entity, &SceneObject::id);
    if (found == document.objects.end() || entity == 0) throw std::invalid_argument("Select a scene entity.");
    auto &object = *found;
    auto &parts = object.components;

    if (kind == "camera") {
        apply(parts.camera, operation, Camera{});
        update_selection(document.active_camera, entity, operation);
    } else if (kind == "environment") {
        apply(parts.environment, operation, Environment{});
        update_selection(document.active_environment, entity, operation);
    } else if (kind == "collider") {
        if (operation == ComponentOperation::Activate) throw std::invalid_argument("Colliders have no active scene slot.");
        apply(parts.collider, operation, ColliderComponent{});
    } else if (kind == "script") {
        if (operation == ComponentOperation::Activate || (operation == ComponentOperation::Attach && source.empty())) {
            throw std::invalid_argument("Attaching a script requires an authored source path.");
        }
        apply(parts.script, operation, ScriptComponent{source.empty() ? source : std::filesystem::absolute(source).lexically_normal()});
    } else if (kind == "mesh-renderer") {
        if (operation == ComponentOperation::Activate || (operation == ComponentOperation::Attach && !reference)) {
            throw std::invalid_argument("Attaching a mesh renderer requires a static mesh asset.");
        }
        if (operation == ComponentOperation::Remove && !parts.mesh_renderer) return;
        if (operation == ComponentOperation::Attach && parts.mesh_renderer && parts.mesh_renderer->mesh == reference) return;
        if (operation == ComponentOperation::Attach && is_local_light(object.shape) && !parts.light) {
            const auto legacy_kind = object.shape == Shape::PointLight ? LightKind::Point : LightKind::Spot;
            parts.light = LightComponent{legacy_kind, object.light};
        }
        apply(parts.mesh_renderer, operation, MeshRendererComponent{reference, {}});
        object.shape = parts.mesh_renderer ? Shape::Mesh : Shape::Group;
        object.mesh.reset();
        object.resolved_primitives.reset();
        object.mesh_source.clear();
        object.mesh_basis = SceneObject{}.mesh_basis;
        object.size = {1, 1, 1};
    } else if (kind == "point-light" || kind == "spot-light" || kind == "directional-light") {
        const auto type = kind == "point-light" ? LightKind::Point : kind == "spot-light" ? LightKind::Spot : LightKind::Directional;
        if (operation == ComponentOperation::Activate && (!parts.light || parts.light->kind != LightKind::Directional ||
                                                           type != LightKind::Directional)) {
            throw std::invalid_argument("Only an attached directional light can be the scene sun.");
        }
        LocalLight properties;
        if (type == LightKind::Directional) properties.intensity = default_directional_intensity;
        apply(parts.light, operation, LightComponent{type, properties});
        if (operation == ComponentOperation::Attach && is_local_light(object.shape)) object.shape = Shape::Group;
        if (document.active_sun == entity && (!parts.light || parts.light->kind != LightKind::Directional)) document.active_sun = 0;
        if (operation == ComponentOperation::Activate) document.active_sun = entity;
    } else {
        throw std::invalid_argument("Unknown entity component.");
    }
}

} // namespace tajs::scene
