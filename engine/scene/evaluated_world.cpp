#include "engine/scene/evaluated_world.h"

#include "engine/assets/primitive_mesh.h"
#include "engine/scene/material_edit.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace tajs::scene {
namespace {

using namespace DirectX;

void add_section(EvaluatedWorld &world, EvaluatedStaticMeshSection section) {
    if (!section.mesh || section.mesh->indices.empty()) throw std::invalid_argument("A mesh placement needs triangle geometry.");
    if (world.sections.empty()) {
        world.bounds = section.bounds;
    } else {
        XMStoreFloat3(&world.bounds.min, XMVectorMin(XMLoadFloat3(&world.bounds.min), XMLoadFloat3(&section.bounds.min)));
        XMStoreFloat3(&world.bounds.max, XMVectorMax(XMLoadFloat3(&world.bounds.max), XMLoadFloat3(&section.bounds.max)));
    }
    world.sections.push_back(std::move(section));
}

void extract_geometry(EvaluatedWorld &world, const SceneObject &object, FXMMATRIX node_transform) {
    if (!has_geometry(object.shape)) return;
    const auto transform = geometry_transform(object, node_transform);
    XMFLOAT4X4 placement;
    XMStoreFloat4x4(&placement, transform);
    if (object.components.mesh_renderer) {
        const auto &component = *object.components.mesh_renderer;
        if (!component.visible) return;
        if (!object.resolved_primitives || object.resolved_primitives->empty()) {
            throw std::invalid_argument("Resolve native mesh assets before evaluating the world.");
        }
        unsigned section = 0;
        for (const auto &primitive : *object.resolved_primitives) {
            if (!primitive.mesh) throw std::invalid_argument("A resolved static mesh section needs geometry.");
            if (object.material_overrides.any()) validate_native_material_geometry(object, primitive);
            add_section(world, {primitive.mesh, placement, resolve_native_material(object, primitive),
                                mesh_bounds(*primitive.mesh, transform, primitive.cylindrical_bounds),
                                object.id, section++, primitive.authored_outward_normals, component.casts_shadows});
        }
        return;
    }
    const auto bounds = object_bounds(object, node_transform);
    if (object.shape == Shape::Mesh) {
        add_section(world, {object.mesh, placement, object.material, bounds, object.id});
    } else {
        const auto kind = object.shape == Shape::Box ? assets::PrimitiveKind::Box : assets::PrimitiveKind::Column;
        add_section(world, {assets::primitive_mesh(kind), placement, object.material, bounds, object.id, 0, true});
    }
}

void extract_light(EvaluatedWorld &world, const SceneObject &object, const SceneTransforms &transforms, std::size_t index) {
    const auto &component = object.components.light;
    LightKind kind;
    if (component) {
        if (component->kind == LightKind::Directional) return;
        kind = component->kind;
        if (kind != LightKind::Point && kind != LightKind::Spot) throw std::invalid_argument("Unknown light component type.");
    } else {
        if (!is_local_light(object.shape)) return;
        kind = object.shape == Shape::SpotLight ? LightKind::Spot : LightKind::Point;
    }
    auto light = component ? component->properties : object.light;
    validate_local_light(kind == LightKind::Spot ? Shape::SpotLight : Shape::PointLight, light);
    if (kind == LightKind::Spot) {
        const auto local_direction = XMVector3Normalize(XMLoadFloat3(&light.direction));
        const auto transformed = XMVector3TransformNormal(local_direction, transforms.world(index));
        const auto absolute = XMVectorAbs(transformed);
        const float maximum = std::max({XMVectorGetX(absolute), XMVectorGetY(absolute), XMVectorGetZ(absolute)});
        if (!std::isfinite(maximum) || maximum == 0) {
            throw std::invalid_argument("A spotlight's world direction must be finite and nonzero.");
        }
        XMStoreFloat3(&light.direction, XMVector3Normalize(transformed / maximum));
    }
    world.local_lights.push_back({object.id, kind, transforms.position(index), light});
}

} // namespace

EvaluatedWorld evaluate_world(const SceneDocument &document) {
    return evaluate_world(document, SceneTransforms(document));
}

EvaluatedWorld evaluate_world(const SceneDocument &document, const SceneTransforms &transforms) {
    EvaluatedWorld world;
    world.camera = evaluate_scene_camera(document, transforms);
    world.environment = scene_environment(document);
    validate_environment(world.environment);
    validate_directional_light(document);
    world.sun = evaluate_scene_sun(document, transforms);
    XMStoreFloat3(&world.sun.direction_to_light, XMVector3Normalize(XMLoadFloat3(&world.sun.direction_to_light)));
    world.sections.reserve(document.objects.size());
    for (std::size_t index = 0; index < document.objects.size(); ++index) {
        const auto &object = document.objects[index];
        extract_geometry(world, object, transforms.world(index));
        extract_light(world, object, transforms, index);
    }
    return world;
}

} // namespace tajs::scene
