#include "engine/scene/document_validation.h"
#include "engine/scene/scene_instances.h"
#include "engine/scene/world_cells.h"

#include <algorithm>
#include <format>
#include <set>
#include <stdexcept>
#include <tuple>
#include <unordered_set>

namespace tajs::scene {
namespace {
using namespace assets;

bool is_kind(AssetDatabase const& database, AssetId const id, AssetKind const kind) {
    auto const* record = database.find(id);
    return record != nullptr && record->kind() == kind;
}

using TerrainRegionCells = std::set<std::tuple<EntityId, int, int>>;

void validate_terrain_region(EntityWorld const& graph, EntityId id, TerrainRegion const& region, StaticMeshAsset const* mesh,
                             TerrainRegionCells& regions) {
    auto const [x, z] = region;
    auto const parent = graph.get<ParentComponent>(id).entity;
    if (!parent || !regions.emplace(parent, x, z).second) {
        throw std::invalid_argument("Each terrain region needs a unique cell under its grid parent.");
    }
    if (!mesh || !mesh->terrain) {
        throw std::invalid_argument("A terrain region requires a native heightfield.");
    }
    auto const& pose = graph.get<TransformComponent>(id);
    if (pose.position.x != x * mesh->terrain->width_m || pose.position.z != z * mesh->terrain->depth_m || pose.position.y != 0 ||
        !DirectX::XMMatrixIsIdentity(DirectX::XMLoadFloat4x4(&pose.local_basis))) {
        throw std::invalid_argument("Use Move region for a cell or transform its grid parent.");
    }
    if (terrain_cell_bytes(*mesh) > default_world_cell_budget) {
        throw std::invalid_argument("A region exceeds the 32 MiB geometry budget. Reduce its sample count before adding it to a grid.");
    }
}

void validate_graph_assets(EntityWorld const& graph, AssetDatabase const& database, std::span<TerrainFoliageInstance const> foliage = {}) {
    std::unordered_set<AssetId, AssetIdHash>                checked_meshes;
    std::unordered_map<AssetId, MaterialAsset, AssetIdHash> materials;
    std::unordered_set<std::string>                         animation_nodes;
    TerrainRegionCells                                      regions;
    auto const validate_placement = [&](EntityId id, StaticMeshComponent const& component, StaticMeshAsset const* local = nullptr) {
        if (!local && component.materials.empty() && !checked_meshes.insert(component.mesh).second) {
            return;
        }
        auto const placement = resolve_static_mesh_placement(id, component, database, local);
        for (auto const& primitive : placement.mesh.primitives) {
            if (!primitive.mesh || (primitive.mesh->indices.empty() && !placement.mesh.terrain)) {
                throw std::invalid_argument("A mesh placement needs triangle geometry.");
            }
            auto const material_id = placement.materials.at(primitive.slot);
            if (!material_id) {
                continue;
            }
            auto const [material, fresh] = materials.try_emplace(material_id);
            if (fresh) {
                material->second = database.resolve_authored_material(material_id);
            }
            try {
                database.validate_authored_material_geometry(*primitive.mesh, material->second);
            } catch (std::runtime_error const& error) {
                auto const* mesh = local ? nullptr : database.find(component.mesh);
                auto const* asset = database.find(material_id);
                throw std::runtime_error("Mesh '" + (mesh ? mesh->name : std::string("local")) + "', material '" +
                                         (asset ? asset->name : asset_id_string(material_id)) + "'. " + error.what());
            }
        }
    };
    // Check ordinary registered references without loading unrelated asset payloads.
    for_each_authored_component([&]<class T>(AuthoredComponent<T> d) {
        if constexpr (!d.asset_fields().empty()) {
            graph.each<T>([&](EntityId, T const& component) {
                for (auto const& [name, field] : d.asset_fields()) {
                    if (auto asset = component.*field; asset && !database.find(asset)) {
                        throw std::invalid_argument(std::format("Missing asset for {}.{}.", d.field, name));
                    }
                }
            });
        }
    });
    for (auto const id : graph.entities()) {
        validate_entity_asset_types(graph, id, database);
        if (auto const* node = graph.try_get<AnimationNodeComponent>(id); node && node->apply_transform) {
            auto parent = id;
            while (parent != 0 && !graph.has<AnimationPlayerComponent>(parent)) {
                parent = graph.get<ParentComponent>(parent).entity;
            }
            if (!animation_nodes.insert(std::to_string(parent) + "/" + std::to_string(node->index)).second) {
                throw std::invalid_argument("An Animation Player cannot bind a source transform to more than one entity.");
            }
        }
        auto const* component = geometry_component(graph, id);
        if (!component) {
            continue;
        }
        auto const* terrain = graph.try_get<TerrainComponent>(id);
        auto const* mesh = entity_mesh(graph, database, id);
        if (terrain && (!mesh || !mesh->terrain)) {
            throw std::invalid_argument("A Terrain component requires a native heightfield.");
        }
        if (component->terrain_region) {
            validate_terrain_region(graph, id, *component->terrain_region, mesh, regions);
        }
        validate_placement(id, *component, terrain ? terrain->local.get() : nullptr);
    }
    std::unordered_set<AssetId, AssetIdHash> foliage_meshes;
    for (auto const& instance : foliage) {
        if (!foliage_meshes.insert(instance.mesh).second) {
            continue;
        }
        auto const* record = database.find(instance.mesh);
        auto const* mesh = record ? record->get<StaticMeshAsset>() : nullptr;
        if (!mesh || mesh->terrain) {
            throw std::invalid_argument("Terrain foliage needs an ordinary static mesh asset.");
        }
        validate_placement(instance.id, {.mesh = instance.mesh});
    }
}

bool same_vector(DirectX::XMFLOAT3 const& first, DirectX::XMFLOAT3 const& second) {
    return first.x == second.x && first.y == second.y && first.z == second.z;
}

bool directional_sky(Environment const& environment) {
    auto const source = environment.sky_source();
    return source == EnvironmentSource::Texture || source == EnvironmentSource::ProceduralAtmosphere;
}

bool same_environment_inputs(std::optional<Environment> const& first, std::optional<Environment> const& second) {
    if (!first || !second || directional_sky(*first))
        return first == second;
    auto normalized = *first;
    normalized.yaw_degrees = second->yaw_degrees;
    normalized.pitch_degrees = second->pitch_degrees;
    normalized.roll_degrees = second->roll_degrees;
    return normalized == *second;
}

bool same_entity_inputs(EntityWorld const& graph, EntityRecord const& first, EntityRecord const& second) {
    auto const same_basis = std::ranges::equal(first.local_basis.m, second.local_basis.m,
                                               [](auto const& a, auto const& b) { return std::ranges::equal(a, b); });
    if (!same_vector(first.position, second.position) || !same_basis) {
        // A global environment samples directions, never the position of its icon.
        // Its transform still drives descendants and any co-located spatial component.
        auto const& parts = first.components;
        if (!parts.environment || first.composition || parts.static_mesh || parts.terrain || parts.camera || parts.light ||
            parts.particle_emitter || parts.cloth_panel || parts.animation_player || parts.animation_node ||
            std::ranges::any_of(graph.entities(), [&](EntityId id) { return graph.get<ParentComponent>(id).entity == first.id; }))
            return false;
        if (!same_basis && directional_sky(*parts.environment))
            return false;
    }
    return first.id == second.id && first.parent == second.parent && first.components.static_mesh == second.components.static_mesh &&
           first.components.terrain == second.components.terrain && first.components.camera == second.components.camera &&
           first.components.light == second.components.light &&
           same_environment_inputs(first.components.environment, second.components.environment) &&
           first.components.visibility == second.components.visibility && first.components.data_layer == second.components.data_layer &&
           first.components.layer_membership == second.components.layer_membership &&
           first.components.particle_emitter == second.components.particle_emitter &&
           first.components.cloth_panel == second.components.cloth_panel &&
           first.components.animation_player == second.components.animation_player &&
           first.components.animation_node == second.components.animation_node && first.composition == second.composition;
}
} // namespace

StaticMeshPlacement resolve_static_mesh_placement(EntityRecord const& entity, assets::AssetDatabase const& database) {
    if (entity.components.terrain) {
        auto const& terrain = *entity.components.terrain;
        return resolve_static_mesh_placement(entity.id, terrain.surface, database, terrain.local.get());
    }
    return resolve_static_mesh_placement(entity.id, entity.components.static_mesh.value(), database);
}

StaticMeshPlacement resolve_static_mesh_placement(EntityId entity, StaticMeshComponent const& component,
                                                  assets::AssetDatabase const& database, assets::StaticMeshAsset const* local) {
    auto const* record = local ? nullptr : database.find(component.mesh);
    auto const* mesh = local ? local : record != nullptr ? record->get<assets::StaticMeshAsset>() : nullptr;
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

void validate_entity_asset_types(EntityWorld const& world, EntityId entity, assets::AssetDatabase const& database) {
    if (auto const* player = world.try_get<AnimationPlayerComponent>(entity);
        player && !is_kind(database, player->source, assets::AssetKind::AnimationSet)) {
        throw std::invalid_argument("An animation player needs an Animation Set asset.");
    }
    if (auto const* player = world.try_get<AnimationPlayerComponent>(entity)) {
        auto const& clips = database.find(player->source)->get<assets::AnimationSetAsset>()->clips;
        if ((!clips.empty() && player->clip >= clips.size()) || (clips.empty() && player->clip != 0U)) {
            throw std::invalid_argument("An animation player references a nonexistent clip.");
        }
    }
    if (auto const* node = world.try_get<AnimationNodeComponent>(entity)) {
        auto        parent = entity;
        std::size_t remaining = world.size();
        while (parent != 0 && !world.has<AnimationPlayerComponent>(parent) && remaining != 0U) {
            parent = world.get<ParentComponent>(parent).entity;
            --remaining;
        }
        if (parent == 0 || !world.has<AnimationPlayerComponent>(parent)) {
            throw std::invalid_argument("An Animation Node needs an ancestor Animation Player.");
        }
        auto const* record = database.find(world.get<AnimationPlayerComponent>(parent).source);
        auto const* source = record ? record->get<assets::AnimationSetAsset>() : nullptr;
        if (!source || node->index >= source->nodes.size() ||
            (node->morph_weights && node->morph_weights->size() != source->nodes[node->index].morph_weights.size())) {
            throw std::invalid_argument("An Animation Node needs a valid source index and matching morph weight count.");
        }
    }
    if (auto const* instance = world.try_get<LinkedSceneInstance>(entity);
        instance && !is_kind(database, instance->source, assets::AssetKind::Scene)) {
        throw std::invalid_argument("A linked Scene requires a Scene source asset.");
    }
    if (auto const* environment = world.try_get<Environment>(entity);
        environment && environment->texture && !is_kind(database, environment->texture, assets::AssetKind::EnvironmentTexture)) {
        throw std::invalid_argument("An environment needs an Environment Texture asset.");
    }
    if (auto const* collider = world.try_get<ColliderComponent>(entity);
        collider && collider->mesh && !is_kind(database, collider->mesh, assets::AssetKind::StaticMesh) &&
        !is_kind(database, collider->mesh, assets::AssetKind::Terrain)) {
        throw std::invalid_argument("A mesh collider needs a Static Mesh asset.");
    }
}

void validate_authored_graph(EntityWorld const& graph, assets::AssetDatabase const& database) {
    auto const resolved = resolve_scene_instances(graph, database);
    static_cast<void>(validate_graph(resolved.graph));
    validate_graph_assets(resolved.graph, database);
}

void validate_authored_scene(SceneDocument const& level, assets::AssetDatabase const& database, SceneValidation purpose) {
    validate_scene_foliage(level);
    auto const resolved = instantiate_scene(level, database);
    static_cast<void>(validate_scene(resolved));
    validate_graph_assets(resolved, database, resolved.foliage);
    // Keep an oversized saved Scene editable. A new transaction must leave
    // each active region independently admissible even at the camera origin.
    if (purpose == SceneValidation::Edit && resolved.registry().count<TerrainComponent>()) {
        for (auto const& cell : index_world_cells(resolved, database).cells) {
            if (cell.bytes > default_world_cell_budget) {
                throw std::invalid_argument(std::format("Terrain region {} needs {} bytes including its props and foliage. "
                                                        "Reduce geometry or move props outside the region to fit the 32 MiB limit.",
                                                        cell.id, cell.bytes));
            }
        }
    }
}

bool asset_edit_affects_graph_validation(assets::AssetRecord const& before, assets::AssetRecord const& after) {
    if (before.shares_payload(after)) {
        return false;
    }
    switch (before.kind()) {
        case assets::AssetKind::Terrain:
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
            // Compression constrains material slots only. AssetDatabase and
            // NativeAssetStore check those edges, including existing BC5
            // referrers. No mesh or scene layout depends on the encoding.
            return false;
        case assets::AssetKind::Scene:
        case assets::AssetKind::AnimationSet:
            return true;
        case assets::AssetKind::EnvironmentTexture:
            return false;
    }
    return false;
}

bool same_render_inputs(EntityWorld const& first, EntityWorld const& second) {
    if (first.size() != second.size() || first.bindings != second.bindings) {
        return false;
    }
    for (std::size_t row = 0; row < first.size(); ++row) {
        if (!same_entity_inputs(first, first.record_at(row), second.record_at(row))) {
            return false;
        }
    }
    return true;
}

bool same_render_inputs(SceneDocument const& first, SceneDocument const& second) {
    return first.active_camera == second.active_camera && first.active_environment == second.active_environment &&
           first.foliage == second.foliage && same_render_inputs(static_cast<EntityWorld const&>(first), second);
}
} // namespace tajs::scene
