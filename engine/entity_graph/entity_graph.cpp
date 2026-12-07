#include "engine/entity_graph/entity_graph.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <stdexcept>
#include <unordered_set>
#include <utility>

namespace tajs::scene {
namespace {
using namespace DirectX;

EntityRecord* find_entity(EntityGraph& document, EntityId const id) {
    auto const found = std::ranges::find(document.objects, id, &EntityRecord::id);
    return id != 0U && found != document.objects.end() ? &*found : nullptr;
}

EntityRecord const& require_entity(EntityGraph const& document, EntityId id) {
    auto const found = std::ranges::find(document.objects, id, &EntityRecord::id);
    if (id == 0U || found == document.objects.end()) {
        throw std::invalid_argument(std::format("Scene entity {} was not found.", id));
    }
    return *found;
}

bool valid_point(XMFLOAT3 point) { return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z); }

void validate_directional_light(LightProperties const& light) {
    auto const& [red, green, blue] = light.color;
    float const intensity = light.intensity;
    if (!std::isfinite(intensity) || intensity < 0.0F) {
        throw std::runtime_error("Directional light illuminance must be finite and nonnegative.");
    }
    for (auto const channel : {red, green, blue}) {
        if (!std::isfinite(channel) || channel < 0.0F) {
            throw std::runtime_error("Directional light RGB must be finite and nonnegative.");
        }
    }
    float const luminance = rec709_luminance(light.color);
    if (intensity > 0.0F && luminance == 0.0F) {
        throw std::runtime_error("A directional light needs a nonzero color at positive illuminance.");
    }
    if (luminance > 0.0F && static_cast<double>(std::max({red, green, blue})) / luminance * intensity > std::numeric_limits<float>::max()) {
        throw std::runtime_error("Directional light radiance exceeds the supported float range.");
    }
}
} // namespace

DirectX::XMVECTOR Camera::forward() const {
    float const horizontal = std::cos(pitch);
    return XMVectorSet(std::sin(yaw) * horizontal, std::sin(pitch), std::cos(yaw) * horizontal, 0.0F);
}

DirectX::XMMATRIX Camera::view() const { return XMMatrixLookToLH(XMLoadFloat3(&position), forward(), XMVectorSet(0.0F, 1.0F, 0.0F, 0.0F)); }

DirectX::XMMATRIX Camera::projection(float const aspect) const {
    float sine{};
    float cosine{};
    XMScalarSinCos(&sine, &cosine, XMConvertToRadians(vertical_fov_degrees * .5F));
    float const height = cosine / sine;
    float const depth = far_distance_m / (far_distance_m - near_distance_m);
    return XMMatrixSet(height / aspect, 0.0F, 0.0F, 0.0F, 0.0F, height, 0.0F, 0.0F, 0.0F, 0.0F, depth, 1.0F, 0.0F, 0.0F,
                       -near_distance_m * depth, 0.0F);
}

void Camera::move(float const forward_distance, float const right_distance, float const up_distance) {
    auto const right = XMVectorSet(std::cos(yaw), 0.0F, -std::sin(yaw), 0.0F);
    auto const offset = forward() * forward_distance + right * right_distance + XMVectorSet(0.0F, up_distance, 0.0F, 0.0F);
    XMStoreFloat3(&position, XMLoadFloat3(&position) + offset);
}

void Camera::turn(float const yaw_delta, float const pitch_delta) {
    yaw = std::remainder(yaw + yaw_delta, XM_2PI);
    pitch = std::clamp(pitch + pitch_delta, -1.55F, 1.55F);
}

EntityId allocate_entity_id(EntityGraph& document) {
    if (document.next_entity_id == 0U || document.next_entity_id >= first_composition_entity_id) {
        throw std::runtime_error("The scene has exhausted its entity IDs.");
    }
    return document.next_entity_id++;
}

void validate_camera_clip(Camera const& camera) {
    validate_camera_clip(CameraComponent{camera.near_distance_m, camera.far_distance_m, camera.vertical_fov_degrees});
}

void validate_camera_clip(CameraComponent const& camera) {
    if (!std::isfinite(camera.near_distance_m) || !std::isfinite(camera.far_distance_m) ||
        camera.near_distance_m < std::numeric_limits<float>::min() || camera.far_distance_m <= camera.near_distance_m) {
        throw std::runtime_error("Camera clipping needs a positive near distance and a farther finite far distance.");
    }
    if (!std::isfinite(camera.vertical_fov_degrees) || camera.vertical_fov_degrees <= 1.0F || camera.vertical_fov_degrees >= 179.0F) {
        throw std::runtime_error("Camera field of view must be between 1 and 179 degrees.");
    }
    if (auto const depth = camera.far_distance_m / (camera.far_distance_m - camera.near_distance_m);
        !std::isfinite(depth * camera.near_distance_m)) {
        throw std::runtime_error("The camera clipping range is too large to project.");
    }
}

void validate_light(LightKind const kind, LightProperties const& light) {
    if (kind == LightKind::Directional) {
        validate_directional_light(light);
        return;
    }
    if (!is_local_light(kind)) {
        throw std::invalid_argument("Unknown light component type.");
    }
    for (auto const& [red, green, blue] = light.color; auto const channel : {red, green, blue}) {
        if (!std::isfinite(channel) || channel < 0.0F || channel > 1.0F) {
            throw std::runtime_error("Local light RGB must be between 0 and 1.");
        }
    }
    if (!std::isfinite(light.intensity) || light.intensity < 0.0F || !std::isfinite(light.range) || light.range <= 0.0F) {
        throw std::runtime_error("Light intensity must be nonnegative and range must be positive.");
    }
    if (kind == LightKind::Spot &&
        !(light.inner_degrees >= 0.0F && light.inner_degrees < light.outer_degrees && light.outer_degrees < 90.0F)) {
        throw std::runtime_error("Spotlight angles must satisfy 0 <= inner < outer < 90 degrees.");
    }
}

void validate_environment(Environment const& environment) {
    if (!std::isfinite(environment.strength) || environment.strength < 0.0F) {
        throw std::runtime_error("Environment strength must be finite and nonnegative.");
    }
    if (!std::isfinite(environment.yaw_degrees)) {
        throw std::runtime_error("Environment yaw must be finite.");
    }
}

EntityId place_mesh(EntityGraph& document, assets::AssetId const mesh, std::string name, XMFLOAT3 position, EntityId const parent) {
    if (!mesh || !valid_point(position)) {
        throw std::invalid_argument("A mesh placement needs an asset ID and a finite position.");
    }
    if (parent != 0U) {
        static_cast<void>(require_entity(document, parent));
    }
    EntityRecord entity;
    entity.name = std::move(name);
    entity.position = position;
    entity.parent = parent;
    entity.components.static_mesh = StaticMeshComponent{.mesh = mesh, .materials = {}};
    entity.id = allocate_entity_id(document);
    return document.objects.emplace_back(std::move(entity)).id;
}

void set_material_slot(EntityGraph& document, EntityId const entity, std::string_view const slot, assets::AssetId const material) {
    auto* object = find_entity(document, entity);
    if (object == nullptr || !object->components.static_mesh || slot.empty()) {
        throw std::invalid_argument("A material assignment needs a Static Mesh component and a named slot.");
    }
    auto&      overrides = object->components.static_mesh->materials;
    auto const found = std::ranges::find(overrides, slot, &MaterialSlotOverride::slot);
    if (!material) {
        if (found != overrides.end()) {
            static_cast<void>(overrides.erase(found));
        }
    } else if (found == overrides.end()) {
        overrides.push_back({.slot = std::string(slot), .material = material});
    } else {
        found->material = material;
    }
}

void validate_components(EntityGraph const& document) {
    for (auto const& entity : document.objects) {
        if (entity.composition) {
            validate_composition_instance(*entity.composition);
        }
        auto const& parts = entity.components;
        if (parts.static_mesh) {
            if (!parts.static_mesh->mesh) {
                throw std::invalid_argument("A Static Mesh component requires a mesh asset ID.");
            }
            std::unordered_set<std::string_view> slots;
            for (auto const& override : parts.static_mesh->materials) {
                if (override.slot.empty() || !override.material || !slots.insert(override.slot).second) {
                    throw std::invalid_argument("Material overrides must name unique slots and valid asset IDs.");
                }
            }
        }
        if (parts.light) {
            validate_light(parts.light->kind, parts.light->properties);
        }
        if (parts.camera) {
            validate_camera_clip(*parts.camera);
        }
        if (parts.environment) {
            validate_environment(*parts.environment);
        }
        if (parts.collider) {
            auto const& collider = *parts.collider;
            if (auto const size = collider.dimensions_m; !valid_point(size) || size.x <= 0.0F || size.y <= 0.0F || size.z <= 0.0F ||
                                                         collider.kind > ColliderComponent::Kind::Mesh ||
                                                         (collider.kind == ColliderComponent::Kind::Mesh && !collider.mesh)) {
                throw std::invalid_argument("A collider needs a valid shape and positive dimensions.");
            }
        }
        if (parts.script && parts.script->source.empty()) {
            throw std::invalid_argument("A script component needs a source path.");
        }
    }
}

std::vector<assets::AssetId> entity_asset_references(EntityRecord const& entity) {
    std::vector<assets::AssetId> references;
    if (entity.composition) {
        references = composition_override_references(*entity.composition);
        references.push_back(entity.composition->source);
    }
    auto const& parts = entity.components;
    if (parts.static_mesh) {
        references.push_back(parts.static_mesh->mesh);
        for (auto const& override : parts.static_mesh->materials) {
            references.push_back(override.material);
        }
    }
    if (parts.environment && parts.environment->texture) {
        references.push_back(parts.environment->texture);
    }
    if (parts.collider && parts.collider->mesh) {
        references.push_back(parts.collider->mesh);
    }
    std::ranges::sort(references);
    auto const unique = std::ranges::unique(references);
    static_cast<void>(references.erase(unique.begin(), unique.end()));
    return references;
}

std::vector<assets::AssetId> graph_asset_references(EntityGraph const& document) {
    std::vector<assets::AssetId> references;
    for (auto const& entity : document.objects) {
        auto const used = entity_asset_references(entity);
        static_cast<void>(references.insert(references.end(), used.begin(), used.end()));
    }
    std::ranges::sort(references);
    auto const unique = std::ranges::unique(references);
    static_cast<void>(references.erase(unique.begin(), unique.end()));
    return references;
}

GraphReferences graph_references(EntityGraph const& graph) {
    GraphReferences result{.dependencies = graph_asset_references(graph), .mesh_slots = {}};
    for (auto const& entity : graph.objects) {
        if (auto const& mesh = entity.components.static_mesh; mesh.has_value()) {
            for (auto const& material : mesh->materials) {
                result.mesh_slots.push_back(
                    {.mesh = mesh->mesh, .slot = material.slot, .entity = entity.id, .material = material.material});
            }
        }
    }
    return result;
}

EntityGraph capture_subgraph(EntityGraph const& document, EntityId const root) {
    static_cast<void>(require_entity(document, root));
    std::unordered_multimap<EntityId, EntityId> children;
    for (auto const& entity : document.objects) {
        static_cast<void>(children.emplace(entity.parent, entity.id));
    }
    std::unordered_set<EntityId> included{root};
    std::vector<EntityId>        pending{root};
    while (!pending.empty()) {
        auto const id = pending.back();
        pending.pop_back();
        auto const [first, last] = children.equal_range(id);
        for (auto child = first; child != last; ++child) {
            if (!included.insert(child->second).second) {
                throw std::invalid_argument("Cannot capture a cyclic hierarchy.");
            }
            pending.push_back(child->second);
        }
    }
    EntityGraph composition;
    composition.next_entity_id = document.next_entity_id;
    composition.objects.reserve(included.size());
    for (auto const& entity : document.objects) {
        if (!included.contains(entity.id)) {
            continue;
        }
        if (auto& entry = composition.objects.emplace_back(entity); entry.id == root) {
            entry.parent = 0U;
            entry.position = {};
        }
    }
    return composition;
}

EntityTransforms validate_graph(EntityGraph const& document) {
    validate_components(document);
    std::unordered_set<EntityId> ids;
    for (auto const& object : document.objects) {
        bool const derived = document.composition_projection && object.id >= first_composition_entity_id;
        if (object.id == 0U || (!derived && object.id >= document.next_entity_id) || !ids.insert(object.id).second) {
            throw std::runtime_error("Entity IDs must be unique, positive, and less than the next entity ID.");
        }
    }
    if (document.next_entity_id == 0U) {
        throw std::runtime_error("Expected a positive next entity ID.");
    }
    return EntityTransforms(document);
}
} // namespace tajs::scene
