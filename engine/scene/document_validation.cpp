#include "engine/scene/document_validation.h"
#include "engine/scene/composition.h"

#include <algorithm>
#include <format>
#include <stdexcept>
#include <unordered_set>

namespace tajs::scene {
namespace {
using namespace assets;

bool is_kind(AssetDatabase const& database, AssetId const id, AssetKind const kind) {
    auto const* record = database.find(id);
    return record != nullptr && record->kind() == kind;
}

void validate_graph_assets(EntityWorld const& graph, AssetDatabase const& database) {
    std::unordered_set<AssetId, AssetIdHash>                checked_meshes;
    std::unordered_map<AssetId, MaterialAsset, AssetIdHash> materials;
    for (auto const id : graph.entities()) {
        validate_entity_asset_types(graph, id, database);
        auto const* component = graph.try_get<StaticMeshComponent>(id);
        if (!component || (component->materials.empty() && !checked_meshes.insert(component->mesh).second)) {
            continue;
        }
        auto const placement = resolve_static_mesh_placement(id, *component, database);
        for (auto const& primitive : placement.mesh.primitives) {
            if (!primitive.mesh || primitive.mesh->indices.empty()) {
                throw std::invalid_argument("A mesh placement needs triangle geometry.");
            }
            auto const id = placement.materials.at(primitive.slot);
            if (id) {
                auto const [material, fresh] = materials.try_emplace(id);
                if (fresh) {
                    material->second = database.resolve_authored_material(id);
                }
                database.validate_authored_material_geometry(*primitive.mesh, material->second);
            }
        }
    }
}

bool same_vector(DirectX::XMFLOAT3 const& first, DirectX::XMFLOAT3 const& second) {
    return first.x == second.x && first.y == second.y && first.z == second.z;
}

template <typename T, typename Equals> bool same_component(std::optional<T> const& first, std::optional<T> const& second, Equals equals) {
    return first.has_value() == second.has_value() && (!first || equals(*first, *second));
}

bool same_mesh(StaticMeshComponent const& first, StaticMeshComponent const& second) {
    return first.mesh == second.mesh && first.visible == second.visible && first.casts_shadows == second.casts_shadows &&
           std::ranges::equal(first.materials, second.materials,
                              [](auto const& a, auto const& b) { return a.slot == b.slot && a.material == b.material; });
}

bool same_camera(CameraComponent const& first, CameraComponent const& second) {
    return first.near_distance_m == second.near_distance_m && first.far_distance_m == second.far_distance_m &&
           first.vertical_fov_degrees == second.vertical_fov_degrees;
}

bool same_light(LightComponent const& first, LightComponent const& second) {
    auto const& a = first.properties;
    auto const& b = second.properties;
    return first.kind == second.kind && same_vector(a.color, b.color) && a.intensity == b.intensity && a.range == b.range &&
           a.inner_degrees == b.inner_degrees && a.outer_degrees == b.outer_degrees && a.shadows == b.shadows;
}

bool same_entity_inputs(EntityRecord const& first, EntityRecord const& second) {
    return first.id == second.id && first.parent == second.parent && same_vector(first.position, second.position) &&
           std::ranges::equal(first.local_basis.m, second.local_basis.m,
                              [](auto const& a, auto const& b) { return std::ranges::equal(a, b); }) &&
           same_component(first.components.static_mesh, second.components.static_mesh, same_mesh) &&
           same_component(first.components.camera, second.components.camera, same_camera) &&
           same_component(first.components.light, second.components.light, same_light) &&
           first.components.environment == second.components.environment && first.composition == second.composition;
}
} // namespace

StaticMeshPlacement resolve_static_mesh_placement(EntityRecord const& entity, assets::AssetDatabase const& database) {
    return resolve_static_mesh_placement(entity.id, entity.components.static_mesh.value(), database);
}

StaticMeshPlacement resolve_static_mesh_placement(EntityId entity, StaticMeshComponent const& component,
                                                  assets::AssetDatabase const& database) {
    auto const* record = database.find(component.mesh);
    auto const* mesh = record != nullptr ? record->get<assets::StaticMeshAsset>() : nullptr;
    if (mesh == nullptr) {
        throw std::invalid_argument(std::format("Missing or incompatible Static Mesh asset {}.", assets::asset_id_string(component.mesh)));
    }
    StaticMeshPlacement placement{.mesh = *mesh, .materials = {}};
    placement.materials.reserve(mesh->slots.size());
    for (auto const& slot : mesh->slots) {
        placement.materials.push_back(slot.material);
    }
    for (auto const& [slot_id, material] : component.materials) {
        auto const slot = std::ranges::find(mesh->slots, slot_id, &assets::MaterialSlot::identifier);
        if (slot == mesh->slots.end()) {
            throw std::invalid_argument(std::format("Entity {} overrides unknown material slot '{}'.", entity, slot_id));
        }
        if (!is_kind(database, material, assets::AssetKind::Material) &&
            !is_kind(database, material, assets::AssetKind::MaterialInstance)) {
            throw std::invalid_argument(std::format("Entity {} overrides material slot '{}' with an incompatible asset.", entity, slot_id));
        }
        placement.materials[static_cast<std::size_t>(slot - mesh->slots.begin())] = material;
    }
    return placement;
}

void validate_entity_asset_types(EntityRecord const& entity, assets::AssetDatabase const& database) {
    if (entity.composition && !is_kind(database, entity.composition->source, assets::AssetKind::Composition)) {
        throw std::invalid_argument("A linked Composition requires a Composition source asset.");
    }
    if (auto const& environment = entity.components.environment;
        environment && environment->texture && !is_kind(database, environment->texture, assets::AssetKind::EnvironmentTexture)) {
        throw std::invalid_argument("An environment needs an Environment Texture asset.");
    }
    if (auto const& collider = entity.components.collider;
        collider && collider->mesh && !is_kind(database, collider->mesh, assets::AssetKind::StaticMesh)) {
        throw std::invalid_argument("A mesh collider needs a Static Mesh asset.");
    }
}

void validate_entity_asset_types(EntityWorld const& world, EntityId entity, assets::AssetDatabase const& database) {
    if (auto const* instance = world.try_get<CompositionInstance>(entity);
        instance && !is_kind(database, instance->source, assets::AssetKind::Composition)) {
        throw std::invalid_argument("A linked Composition requires a Composition source asset.");
    }
    if (auto const* environment = world.try_get<Environment>(entity);
        environment && environment->texture && !is_kind(database, environment->texture, assets::AssetKind::EnvironmentTexture)) {
        throw std::invalid_argument("An environment needs an Environment Texture asset.");
    }
    if (auto const* collider = world.try_get<ColliderComponent>(entity);
        collider && collider->mesh && !is_kind(database, collider->mesh, assets::AssetKind::StaticMesh)) {
        throw std::invalid_argument("A mesh collider needs a Static Mesh asset.");
    }
}

void validate_authored_graph(EntityWorld const& graph, assets::AssetDatabase const& database) {
    auto const resolved = resolve_compositions(graph, database);
    static_cast<void>(validate_graph(resolved.graph));
    validate_graph_assets(resolved.graph, database);
}

void validate_authored_level(LevelDocument const& level, assets::AssetDatabase const& database) {
    auto resolved = level;
    static_cast<EntityWorld&>(resolved) = resolve_compositions(level, database).graph;
    static_cast<void>(validate_level(resolved));
    validate_graph_assets(resolved, database);
}

bool asset_edit_affects_graph_validation(assets::AssetRecord const& before, assets::AssetRecord const& after) {
    if (before.shares_payload(after)) {
        return false;
    }
    switch (before.kind()) {
        case assets::AssetKind::StaticMesh:
            return true;
        case assets::AssetKind::Material:
            return before.get<assets::MaterialAsset>()->textures != after.get<assets::MaterialAsset>()->textures;
        case assets::AssetKind::MaterialInstance: {
            auto const& first = *before.get<assets::MaterialInstanceAsset>();
            auto const& second = *after.get<assets::MaterialInstanceAsset>();
            if (first.parent != second.parent) {
                return true;
            }
            constexpr auto first_texture = static_cast<std::size_t>(assets::MaterialProperty::BaseColorTexture);
            for (std::size_t index = 0; index < first.overrides.textures.size(); ++index) {
                auto const slot = first_texture + index;
                if (first.overridden.test(slot) != second.overridden.test(slot) ||
                    (first.overridden.test(slot) && first.overrides.textures[index] != second.overrides.textures[index])) {
                    return true;
                }
            }
            return false;
        }
        case assets::AssetKind::Texture2D:
            return before.texture_compression() != after.texture_compression();
        case assets::AssetKind::Composition:
            return true;
        case assets::AssetKind::EnvironmentTexture:
            return false;
    }
    return false;
}

bool same_render_inputs(EntityWorld const& first, EntityWorld const& second) {
    if (first.size() != second.size()) {
        return false;
    }
    for (std::size_t row = 0; row < first.size(); ++row) {
        if (!same_entity_inputs(first.record_at(row), second.record_at(row))) {
            return false;
        }
    }
    return true;
}

bool same_render_inputs(LevelDocument const& first, LevelDocument const& second) {
    return first.active_camera == second.active_camera && first.active_environment == second.active_environment &&
           first.active_sun == second.active_sun && same_render_inputs(static_cast<EntityWorld const&>(first), second);
}
} // namespace tajs::scene
