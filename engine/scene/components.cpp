#include "engine/scene/components.h"
#include "engine/scene/document_validation.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

namespace tajs::scene {
namespace {
using namespace DirectX;

EntityRecord const& require_entity(EntityGraph const& document, EntityId id) {
    auto const found = std::ranges::find(document.objects, id, &EntityRecord::id);
    if (id == 0U || found == document.objects.end()) {
        throw std::invalid_argument(std::format("Scene entity {} was not found.", id));
    }
    return *found;
}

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

Camera evaluate_camera(EntityRecord const& entity, FXMMATRIX world) {
    if (!entity.components.camera) {
        throw std::invalid_argument("The entity needs a Camera component.");
    }
    auto const& optics = *entity.components.camera;
    Camera      camera{.near_distance_m = optics.near_distance_m,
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

template <typename Document, typename Component>
auto active_component(Document& document, EntityId id, std::optional<Component> EntityComponents::* field) {
    auto found = std::ranges::find(document.objects, id, &EntityRecord::id);
    using Pointer = decltype(std::addressof(*(found->components.*field)));
    if (id == 0U || found == document.objects.end() || !(found->components.*field)) {
        return Pointer{};
    }
    return std::addressof(*(found->components.*field));
}
} // namespace

void validate_active_components(LevelDocument const& document) {
    auto const deferred = [&](EntityId id) {
        if (document.composition_projection) {
            return false;
        }
        if (id >= first_composition_entity_id) {
            return std::ranges::any_of(document.objects, [](auto const& entity) { return entity.composition.has_value(); });
        }
        auto const found = std::ranges::find(document.objects, id, &EntityRecord::id);
        return found != document.objects.end() && found->composition.has_value();
    };
    // The native codec has no asset catalog. Membership on linked roots/derived members
    // is checked by validate_authored_level after expanding the source definitions.
    if (document.active_camera != 0U && !deferred(document.active_camera) &&
        !require_entity(document, document.active_camera).components.camera) {
        throw std::invalid_argument("The active camera entity needs a camera component.");
    }
    if (document.active_environment != 0U && !deferred(document.active_environment) &&
        !require_entity(document, document.active_environment).components.environment) {
        throw std::invalid_argument("The active environment entity needs an environment component.");
    }
    if (document.active_sun != 0U && !deferred(document.active_sun)) {
        if (auto const& light = require_entity(document, document.active_sun).components.light;
            !light || light->kind != LightKind::Directional) {
            throw std::invalid_argument("The active sun entity needs a directional light component.");
        }
    }
}

Camera evaluate_scene_camera(LevelDocument const& document) {
    if (document.active_camera == 0U) {
        return {};
    }
    return evaluate_scene_camera(document, EntityTransforms(document));
}

Camera evaluate_scene_camera(LevelDocument const& document, EntityTransforms const& transforms) {
    if (document.active_camera == 0U) {
        return {};
    }
    auto const& entity = require_entity(document, document.active_camera);
    return evaluate_camera(entity, transforms.world(static_cast<std::size_t>(&entity - document.objects.data())));
}

Camera evaluate_entity_camera(EntityGraph const& document, EntityId const entity) {
    auto const&            object = require_entity(document, entity);
    EntityTransforms const transforms(document);
    return evaluate_camera(object, transforms.world(static_cast<std::size_t>(&object - document.objects.data())));
}

CameraComponent* authored_camera(LevelDocument& document) {
    return active_component(document, document.active_camera, &EntityComponents::camera);
}

CameraComponent const* authored_camera(LevelDocument const& document) {
    return active_component(document, document.active_camera, &EntityComponents::camera);
}

LightComponent* authored_sun(LevelDocument& document) { return active_component(document, document.active_sun, &EntityComponents::light); }

LightComponent const* authored_sun(LevelDocument const& document) {
    return active_component(document, document.active_sun, &EntityComponents::light);
}

Environment* authored_environment(LevelDocument& document) {
    return active_component(document, document.active_environment, &EntityComponents::environment);
}

Environment const* authored_environment(LevelDocument const& document) {
    return active_component(document, document.active_environment, &EntityComponents::environment);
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
    auto const&      entity = require_entity(document, document.active_sun);
    auto const&      light = entity.components.light.value().properties;
    auto const       world = transforms.world(static_cast<std::size_t>(&entity - document.objects.data()));
    DirectionalLight result{.direction_to_light = {}, .color = light.color, .illuminance = light.intensity, .shadows = light.shadows};
    XMStoreFloat3(&result.direction_to_light, -normalized_direction(world.r[2]));
    return result;
}

assets::CompositionAsset capture_composition(EntityGraph const& document, EntityId const root) {
    return {.graph = capture_subgraph(document, root)};
}

std::vector<EntityId> instantiate_composition(EntityGraph& document, assets::CompositionAsset const& composition,
                                              assets::AssetDatabase const& database, EntityId const parent, XMFLOAT3 offset) {
    if (!valid_point(offset)) {
        throw std::invalid_argument("A composition placement needs a finite offset.");
    }
    if (parent != 0U) {
        static_cast<void>(require_entity(document, parent));
    }
    auto parsed = composition.graph;
    if (parsed.objects.empty()) {
        throw std::invalid_argument("A reusable composition needs at least one entity.");
    }
    validate_authored_graph(parsed, database);
    auto                                   next = document.next_entity_id;
    std::unordered_map<EntityId, EntityId> remapping;
    std::vector<EntityId>                  roots;
    for (auto const& entity : parsed.objects) {
        if (next == 0U || next == std::numeric_limits<EntityId>::max()) {
            throw std::overflow_error("Scene entity IDs exhausted.");
        }
        static_cast<void>(remapping.emplace(entity.id, next++));
    }
    for (auto& entity : parsed.objects) {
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
    }
    document.objects.reserve(document.objects.size() + parsed.objects.size());
    for (auto& entity : parsed.objects) {
        document.objects.push_back(std::move(entity));
    }
    document.next_entity_id = next;
    return roots;
}
} // namespace tajs::scene
