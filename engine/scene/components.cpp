#include "engine/scene/components.h"
#include "engine/scene/native_level.h"

#include "engine/scene/material_edit.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

namespace tajs::scene {
namespace {
using namespace DirectX;

SceneObject *find_entity(SceneDocument &document, EntityId id) {
    const auto found = std::ranges::find(document.objects, id, &SceneObject::id);
    return id && found != document.objects.end() ? &*found : nullptr;
}

const SceneObject &require_entity(const SceneDocument &document, EntityId id) {
    const auto found = std::ranges::find(document.objects, id, &SceneObject::id);
    if (!id || found == document.objects.end()) {
        throw std::invalid_argument(std::format("Scene entity {} was not found.", id));
    }
    return *found;
}

template<class T>
const T &require_asset(const assets::AssetDatabase &database, assets::AssetId id) {
    const auto *record = database.find(id);
    if (const auto *payload = record ? record->get<T>() : nullptr) return *payload;
    throw std::invalid_argument(std::format("Missing or incompatible scene asset {}.", assets::asset_id_string(id)));
}

bool valid_point(XMFLOAT3 point) {
    return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z);
}

XMVECTOR normalized_direction(FXMVECTOR vector) {
    XMFLOAT3 components;
    XMStoreFloat3(&components, vector);
    const auto extent = std::max({std::abs(components.x), std::abs(components.y), std::abs(components.z)});
    if (extent == 0 || !valid_point(components)) throw std::invalid_argument("Entity transform produces an invalid direction.");
    return XMVector3Normalize(vector / extent);
}

void validate_camera_component(const Camera &camera) {
    validate_camera_clip(camera);
    if (!valid_point(camera.position) || !std::isfinite(camera.yaw) || !std::isfinite(camera.pitch)) {
        throw std::invalid_argument("Camera component offsets must be finite.");
    }
}

void validate_light_component(const LightComponent &light) {
    if (light.kind == LightKind::Directional) {
        SceneDocument directional;
        directional.direction_to_light = light.properties.direction;
        directional.directional_color = light.properties.color;
        directional.directional_intensity = light.properties.intensity;
        validate_directional_light(directional);
    } else {
        if (light.kind != LightKind::Point && light.kind != LightKind::Spot) {
            throw std::invalid_argument("Unknown light component type.");
        }
        validate_local_light(light.kind == LightKind::Spot ? Shape::SpotLight : Shape::PointLight, light.properties);
    }
}

void resolve_environment(Environment &environment, const assets::AssetDatabase &database) {
    environment.encoded.reset();
    if (environment.texture) {
        const auto &texture = require_asset<assets::EnvironmentTextureAsset>(database, environment.texture);
        // Alias bytes through their record so a queued renderer snapshot owns its data.
        environment.encoded = {database.find(environment.texture)->payload_data(), &texture.encoded};
    }
}

std::shared_ptr<const std::vector<ResolvedPrimitive>> resolve_mesh(const SceneObject &entity,
    const assets::AssetDatabase &database, std::unordered_map<assets::AssetId, assets::SurfaceMaterial, assets::AssetIdHash> &materials) {
    const auto &renderer = *entity.components.mesh_renderer;
    const auto &mesh = require_asset<assets::StaticMeshAsset>(database, renderer.mesh);
    if (mesh.primitives.empty()) throw std::invalid_argument("A static mesh needs geometry.");
    std::vector<assets::AssetId> assignments;
    assignments.reserve(mesh.slots.size());
    for (const auto &slot : mesh.slots) assignments.push_back(slot.material);
    for (const auto &override : renderer.materials) {
        const auto slot = std::ranges::find(mesh.slots, override.slot, &assets::MaterialSlot::identifier);
        if (slot == mesh.slots.end()) {
            throw std::invalid_argument(std::format("Entity {} overrides unknown material slot '{}'.", entity.id, override.slot));
        }
        assignments[static_cast<std::size_t>(slot - mesh.slots.begin())] = override.material;
    }

    auto result = std::make_shared<std::vector<ResolvedPrimitive>>();
    result->reserve(mesh.primitives.size());
    for (const auto &primitive : mesh.primitives) {
        const auto id = assignments.at(primitive.slot);
        if (id) {
            auto material = materials.find(id);
            if (material == materials.end()) material = materials.emplace(id, database.resolve_material(id)).first;
            result->push_back({primitive.mesh, material->second, primitive.authored_outward_normals, primitive.cylindrical_bounds});
        } else {
            result->push_back({primitive.mesh, {}, primitive.authored_outward_normals, primitive.cylindrical_bounds});
        }
        if (!entity.material_overrides.any()) validate_native_material_geometry(entity, result->back());
    }
    return result;
}
} // namespace

EntityId place_mesh(SceneDocument &document, assets::AssetId mesh, std::string name, XMFLOAT3 position, EntityId parent) {
    if (!mesh || !valid_point(position)) throw std::invalid_argument("A mesh placement needs an asset ID and a finite position.");
    if (parent != 0) static_cast<void>(require_entity(document, parent));
    SceneObject entity;
    entity.shape = Shape::Mesh;
    entity.name = std::move(name);
    entity.position = position;
    entity.parent = parent;
    entity.components.mesh_renderer = MeshRendererComponent{mesh, {}};
    entity.id = allocate_entity_id(document);
    return document.objects.emplace_back(std::move(entity)).id;
}

void set_material_slot(SceneDocument &document, EntityId entity, std::string_view slot, assets::AssetId material) {
    auto *object = find_entity(document, entity);
    if (!object || !object->components.mesh_renderer || slot.empty()) {
        throw std::invalid_argument("A material assignment needs a mesh renderer and a named slot.");
    }
    auto &overrides = object->components.mesh_renderer->materials;
    const auto found = std::ranges::find(overrides, slot, &MaterialSlotOverride::slot);
    if (!material) {
        if (found != overrides.end()) overrides.erase(found);
    } else if (found == overrides.end()) {
        overrides.push_back({std::string(slot), material});
    } else {
        found->material = material;
    }
}

void validate_components(const SceneDocument &document) {
    for (const auto &entity : document.objects) {
        const auto &parts = entity.components;
        if (parts.mesh_renderer) {
            if (!parts.mesh_renderer->mesh || entity.shape != Shape::Mesh || !entity.mesh_source.empty()) {
                throw std::invalid_argument("A native mesh renderer requires an asset ID and an entity with native mesh geometry.");
            }
            std::unordered_set<std::string_view> slots;
            for (const auto &override : parts.mesh_renderer->materials) {
                if (override.slot.empty() || !override.material || !slots.insert(override.slot).second) {
                    throw std::invalid_argument("Material overrides must name unique slots and valid asset IDs.");
                }
            }
        }
        if (parts.light) validate_light_component(*parts.light);
        if (parts.camera) validate_camera_component(*parts.camera);
        if (parts.environment) validate_environment(*parts.environment);
        if (parts.collider) {
            const auto &collider = *parts.collider;
            const auto size = collider.dimensions_m;
            if (!valid_point(size) || size.x <= 0 || size.y <= 0 || size.z <= 0 ||
                collider.kind > ColliderComponent::Kind::Mesh || (collider.kind == ColliderComponent::Kind::Mesh && !collider.mesh)) {
                throw std::invalid_argument("A collider needs a valid shape and positive dimensions.");
            }
        }
        if (parts.script && parts.script->source.empty()) throw std::invalid_argument("A script component needs a source path.");
    }
    if (document.active_camera && !require_entity(document, document.active_camera).components.camera) {
        throw std::invalid_argument("The active camera entity needs a camera component.");
    }
    if (document.active_environment && !require_entity(document, document.active_environment).components.environment) {
        throw std::invalid_argument("The active environment entity needs an environment component.");
    }
    if (document.active_sun) {
        const auto &light = require_entity(document, document.active_sun).components.light;
        if (!light || light->kind != LightKind::Directional) {
            throw std::invalid_argument("The active sun entity needs a directional light component.");
        }
    }
}

void resolve_scene_assets(SceneDocument &document, const assets::AssetDatabase &database) {
    validate_components(document);
    using Primitives = std::shared_ptr<const std::vector<ResolvedPrimitive>>;
    struct MeshUpdate { SceneObject *entity; Primitives primitives; assets::SurfaceMaterial preview; };
    std::vector<MeshUpdate> meshes;
    using EnvironmentBytes = std::shared_ptr<const std::vector<std::uint8_t>>;
    std::vector<std::pair<Environment *, EnvironmentBytes>> environments;
    const auto stage_environment = [&](Environment &environment) {
        auto resolved = environment;
        resolve_environment(resolved, database);
        environments.emplace_back(&environment, std::move(resolved.encoded));
    };
    stage_environment(document.environment);
    std::unordered_map<assets::AssetId, assets::SurfaceMaterial, assets::AssetIdHash> materials;
    std::unordered_map<assets::AssetId, Primitives, assets::AssetIdHash> shared_meshes;
    for (auto &entity : document.objects) {
        if (const auto &renderer = entity.components.mesh_renderer) {
            Primitives primitives;
            if (renderer->materials.empty() && entity.material_overrides.none()) {
                const auto [it, inserted] = shared_meshes.try_emplace(renderer->mesh);
                if (inserted) it->second = resolve_mesh(entity, database, materials);
                primitives = it->second;
            } else {
                primitives = resolve_mesh(entity, database, materials);
                if (entity.material_overrides.any()) {
                    for (const auto &primitive : *primitives) validate_native_material_geometry(entity, primitive);
                }
            }
            auto preview = resolve_native_material(entity, primitives->front());
            meshes.push_back({&entity, std::move(primitives), std::move(preview)});
        }
        if (entity.components.environment) stage_environment(*entity.components.environment);
        if (entity.components.collider && entity.components.collider->mesh) {
            static_cast<void>(require_asset<assets::StaticMeshAsset>(database, entity.components.collider->mesh));
        }
    }
    for (auto &[entity, primitives, preview] : meshes) {
        entity->mesh = primitives->front().mesh;
        entity->material = std::move(preview);
        entity->resolved_primitives = std::move(primitives);
    }
    for (auto &[environment, bytes] : environments) environment->encoded = std::move(bytes);
}

std::vector<assets::AssetId> entity_asset_references(const SceneObject &entity) {
    std::vector<assets::AssetId> references;
    const auto &parts = entity.components;
    if (parts.mesh_renderer) {
        references.push_back(parts.mesh_renderer->mesh);
        for (const auto &override : parts.mesh_renderer->materials) references.push_back(override.material);
    }
    if (parts.environment && parts.environment->texture) references.push_back(parts.environment->texture);
    if (parts.collider && parts.collider->mesh) references.push_back(parts.collider->mesh);
    std::ranges::sort(references);
    const auto unique = std::ranges::unique(references);
    references.erase(unique.begin(), unique.end());
    return references;
}

std::vector<assets::AssetId> scene_asset_references(const SceneDocument &document) {
    std::vector<assets::AssetId> references;
    if (document.environment.texture) references.push_back(document.environment.texture);
    for (const auto &entity : document.objects) {
        const auto used = entity_asset_references(entity);
        references.insert(references.end(), used.begin(), used.end());
    }
    std::ranges::sort(references);
    const auto unique = std::ranges::unique(references);
    references.erase(unique.begin(), unique.end());
    return references;
}

Camera evaluate_scene_camera(const SceneDocument &document) {
    if (!document.active_camera) return document.camera;
    return evaluate_scene_camera(document, SceneTransforms(document));
}

Camera evaluate_scene_camera(const SceneDocument &document, const SceneTransforms &transforms) {
    if (!document.active_camera) return document.camera;
    const auto &entity = require_entity(document, document.active_camera);
    auto camera = entity.components.camera.value();
    const auto world = transforms.world(static_cast<std::size_t>(&entity - document.objects.data()));
    XMStoreFloat3(&camera.position, XMVector3TransformCoord(XMLoadFloat3(&camera.position), world));
    if (!valid_point(camera.position)) throw std::invalid_argument("Entity transform produces an invalid camera position.");
    const auto forward = normalized_direction(XMVector3TransformNormal(camera.forward(), world));
    camera.yaw = camera.pitch = 0;
    camera.turn(std::atan2(XMVectorGetX(forward), XMVectorGetZ(forward)), std::asin(std::clamp(XMVectorGetY(forward), -1.f, 1.f)));
    return camera;
}

const Environment &scene_environment(const SceneDocument &document) {
    if (!document.active_environment) return document.environment;
    return require_entity(document, document.active_environment).components.environment.value();
}

DirectionalLight evaluate_scene_sun(const SceneDocument &document, const SceneTransforms &transforms) {
    if (!document.active_sun) return {document.direction_to_light, document.directional_color, document.directional_intensity, true};
    const auto &entity = require_entity(document, document.active_sun);
    const auto &light = entity.components.light.value().properties;
    const auto world = transforms.world(static_cast<std::size_t>(&entity - document.objects.data()));
    DirectionalLight result{{}, light.color, light.intensity, light.shadows};
    const auto local = normalized_direction(XMLoadFloat3(&light.direction));
    XMStoreFloat3(&result.direction_to_light, -normalized_direction(XMVector3TransformNormal(local, world)));
    return result;
}

assets::PrefabAsset capture_prefab(const SceneDocument &document, EntityId root) {
    static_cast<void>(require_entity(document, root));
    std::unordered_multimap<EntityId, EntityId> children;
    for (const auto &entity : document.objects) children.emplace(entity.parent, entity.id);
    std::unordered_set<EntityId> included{root};
    std::vector<EntityId> pending{root};
    while (!pending.empty()) {
        const auto id = pending.back();
        pending.pop_back();
        const auto [first, last] = children.equal_range(id);
        for (auto child = first; child != last; ++child) {
            if (!included.insert(child->second).second) throw std::invalid_argument("Cannot capture a cyclic hierarchy.");
            pending.push_back(child->second);
        }
    }
    SceneDocument prefab;
    prefab.next_entity_id = document.next_entity_id;
    prefab.objects.reserve(included.size());
    for (const auto &entity : document.objects) {
        if (!included.contains(entity.id)) continue;
        auto &entry = prefab.objects.emplace_back(entity);
        if (entry.id == root) {
            entry.parent = 0;
            entry.position = {};
        }
    }
    return {encode_native_graph(prefab), scene_asset_references(prefab)};
}

std::vector<EntityId> instantiate_prefab(SceneDocument &document, const assets::PrefabAsset &prefab,
                                         const assets::AssetDatabase &database, EntityId parent, XMFLOAT3 offset) {
    if (!valid_point(offset)) throw std::invalid_argument("A prefab placement needs a finite offset.");
    if (parent) static_cast<void>(require_entity(document, parent));
    const auto start = prefab.scene.find_first_not_of(" \t\r\n");
    auto parsed = start != std::string::npos && prefab.scene[start] == '{'
        ? decode_native_graph(prefab.scene) : decode_legacy_composition(prefab.scene);
    if (parsed.objects.empty()) throw std::invalid_argument("A reusable composition needs at least one entity.");
    auto references = prefab.references;
    std::ranges::sort(references);
    if (scene_asset_references(parsed) != references) {
        throw std::invalid_argument("Composition dependency metadata does not match its entity references.");
    }
    resolve_scene_assets(parsed, database);
    auto next = document.next_entity_id;
    std::unordered_map<EntityId, EntityId> remapping;
    std::vector<EntityId> roots;
    for (const auto &entity : parsed.objects) {
        if (!next || next == std::numeric_limits<EntityId>::max()) throw std::overflow_error("Scene entity IDs exhausted.");
        remapping.emplace(entity.id, next++);
    }
    for (auto &entity : parsed.objects) {
        entity.id = remapping.at(entity.id);
        if (entity.parent) {
            entity.parent = remapping.at(entity.parent);
        } else {
            entity.parent = parent;
            entity.position = {entity.position.x + offset.x, entity.position.y + offset.y, entity.position.z + offset.z};
            if (!valid_point(entity.position)) throw std::overflow_error("Prefab placement is outside the scene coordinate range.");
            roots.push_back(entity.id);
        }
    }
    document.objects.reserve(document.objects.size() + parsed.objects.size());
    for (auto &entity : parsed.objects) document.objects.push_back(std::move(entity));
    document.next_entity_id = next;
    return roots;
}

} // namespace tajs::scene
