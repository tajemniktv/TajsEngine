#include "engine/scene/components.h"
#include "engine/scene/document_validation.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <stdexcept>
#include <unordered_map>

namespace tajs::scene {
namespace {
using namespace DirectX;

bool valid_point(XMFLOAT3 point) { return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z); }

XMVECTOR normalized_direction(FXMVECTOR vector) {
    XMFLOAT3 components{};
    XMStoreFloat3(&components, vector);
    auto const extent = std::max({std::abs(components.x), std::abs(components.y), std::abs(components.z)});
    if (extent == 0.0F || !valid_point(components)) {
        throw std::invalid_argument("Entity transform produces an invalid direction.");
    }
    return XMVector3Normalize(vector / extent);
}

Camera evaluate_camera(CameraComponent const& optics, FXMMATRIX world) {
    Camera camera{.near_distance_m = optics.near_distance_m,
                  .far_distance_m = optics.far_distance_m,
                  .vertical_fov_degrees = optics.vertical_fov_degrees};
    XMStoreFloat3(&camera.position, world.r[3]);
    if (!valid_point(camera.position)) {
        throw std::invalid_argument("Entity transform produces an invalid camera position.");
    }
    auto const forward = normalized_direction(world.r[2]);
    camera.turn(std::atan2(XMVectorGetX(forward), XMVectorGetZ(forward)), std::asin(std::clamp(XMVectorGetY(forward), -1.F, 1.F)));
    return camera;
}

std::size_t require_transform(EntityTransforms const& transforms, EntityId entity) {
    auto const row = transforms.index(entity);
    if (!row) {
        throw std::invalid_argument(std::format("Scene entity {} was not found.", entity));
    }
    return *row;
}
} // namespace

void validate_active_components(LevelDocument const& document) {
    auto const deferred = [&](EntityId id) {
        if (document.composition_projection) {
            return false;
        }
        if (id >= first_composition_entity_id) {
            bool linked = false;
            document.each<CompositionInstance>([&](EntityId, auto const&) { linked = true; });
            return linked;
        }
        return document.try_get<CompositionInstance>(id) != nullptr;
    };
    // The native codec has no asset catalog. Linked member selections are checked
    // after source definitions have been resolved by validate_authored_level.
    if (document.active_camera != 0U && !deferred(document.active_camera) && !authored_camera(document)) {
        throw std::invalid_argument("The active camera entity needs a camera component.");
    }
    if (document.active_environment != 0U && !deferred(document.active_environment) && !authored_environment(document)) {
        throw std::invalid_argument("The active environment entity needs an environment component.");
    }
    if (document.active_sun != 0U && !deferred(document.active_sun)) {
        auto const* light = authored_sun(document);
        if (!light || light->kind != LightKind::Directional) {
            throw std::invalid_argument("The active sun entity needs a directional light component.");
        }
    }
}

Camera evaluate_scene_camera(LevelDocument const& document) {
    return document.active_camera == 0U ? Camera{} : evaluate_scene_camera(document, EntityTransforms(document));
}

Camera evaluate_scene_camera(LevelDocument const& document, EntityTransforms const& transforms) {
    if (document.active_camera == 0U) {
        return {};
    }
    return evaluate_camera(document.get<CameraComponent>(document.active_camera),
                           transforms.world(require_transform(transforms, document.active_camera)));
}

Camera evaluate_entity_camera(EntityWorld const& document, EntityId const entity) {
    EntityTransforms const transforms(document);
    return evaluate_camera(document.get<CameraComponent>(entity), transforms.world(require_transform(transforms, entity)));
}

CameraComponent const* authored_camera(LevelDocument const& document) { return document.try_get<CameraComponent>(document.active_camera); }
LightComponent const* authored_sun(LevelDocument const& document) { return document.try_get<LightComponent>(document.active_sun); }
Environment const* authored_environment(LevelDocument const& document) {
    return document.try_get<Environment>(document.active_environment);
}

Environment const& scene_environment(LevelDocument const& document) {
    static constexpr Environment empty{};
    auto const*                  environment = authored_environment(document);
    return environment != nullptr ? *environment : empty;
}

DirectionalLight evaluate_scene_sun(LevelDocument const& document, EntityTransforms const& transforms) {
    if (document.active_sun == 0U) {
        return {.direction_to_light = {0.0F, 1.0F, 0.0F}, .color = {}, .illuminance = 0.0F, .shadows = false};
    }
    auto const&      light = document.get<LightComponent>(document.active_sun).properties;
    auto const       world = transforms.world(require_transform(transforms, document.active_sun));
    DirectionalLight result{.direction_to_light = {}, .color = light.color, .illuminance = light.intensity, .shadows = light.shadows};
    XMStoreFloat3(&result.direction_to_light, -normalized_direction(world.r[2]));
    return result;
}

assets::CompositionAsset capture_composition(EntityWorld const& document, EntityId const root) {
    return {.graph = capture_subgraph(document, root)};
}

std::vector<EntityId> instantiate_composition(EntityWorld& document, assets::CompositionAsset const& composition,
                                              assets::AssetDatabase const& database, EntityId const parent, XMFLOAT3 offset) {
    if (!valid_point(offset) || (parent != 0U && !document.contains(parent))) {
        throw std::invalid_argument("A composition placement needs a finite offset and an existing parent.");
    }
    if (composition.graph.empty()) {
        throw std::invalid_argument("A reusable composition needs at least one entity.");
    }
    validate_authored_graph(composition.graph, database);
    auto                                   staged = document;
    auto                                   records = composition.graph.records();
    std::unordered_map<EntityId, EntityId> remapping;
    std::vector<EntityId>                  roots;
    for (auto const& entity : records) {
        remapping.emplace(entity.id, allocate_entity_id(staged));
    }
    staged.reserve(staged.size() + records.size());
    for (auto& entity : records) {
        entity.id = remapping.at(entity.id);
        if (entity.parent != 0U) {
            entity.parent = remapping.at(entity.parent);
        } else {
            entity.parent = parent;
            entity.position = {entity.position.x + offset.x, entity.position.y + offset.y, entity.position.z + offset.z};
            if (!valid_point(entity.position)) {
                throw std::overflow_error("Composition placement is outside the scene coordinate range.");
            }
            roots.push_back(entity.id);
        }
        staged.insert(std::move(entity));
    }
    document = std::move(staged);
    return roots;
}
} // namespace tajs::scene
