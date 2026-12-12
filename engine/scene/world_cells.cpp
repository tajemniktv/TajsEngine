#include "engine/scene/world_cells.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <unordered_map>

namespace tajs::scene {
assets::StaticMeshAsset const* entity_mesh(EntityWorld const& graph, assets::AssetDatabase const& database, EntityId entity) {
    if (!entity || !graph.contains(entity)) {
        return nullptr;
    }
    if (auto const* terrain = graph.try_get<TerrainComponent>(entity); terrain && terrain->local) {
        return terrain->local.get();
    }
    auto const* placement = geometry_component(graph, entity);
    auto const* record = placement ? database.find(placement->mesh) : nullptr;
    return record ? record->get<assets::StaticMeshAsset>() : nullptr;
}

std::shared_ptr<assets::StaticMeshAsset const> terrain_data(EntityWorld const& graph, assets::AssetDatabase const& database,
                                                            EntityId entity) {
    if (!entity || !graph.contains(entity)) {
        return {};
    }
    if (auto const* terrain = graph.try_get<TerrainComponent>(entity); terrain && terrain->local) {
        return terrain->local;
    }
    auto const* placement = geometry_component(graph, entity);
    auto const* record = placement ? database.find(placement->mesh) : nullptr;
    auto const* mesh = record ? record->get<assets::StaticMeshAsset>() : nullptr;
    return mesh && mesh->terrain ? std::shared_ptr<assets::StaticMeshAsset const>{record->payload_data(), mesh} : nullptr;
}

namespace {
void evaluate_anchor(EntityWorld& graph, assets::AssetDatabase const& database, EntityId id, float reference) {
    auto const* mesh = entity_mesh(graph, database, graph.get<ParentComponent>(id).entity);
    if (!mesh || !mesh->terrain) {
        return;
    }
    auto       pose = graph.get<TransformComponent>(id);
    auto const height = assets::terrain_surface_height(*mesh->terrain, pose.position.x, pose.position.z);
    if (height && *height != reference) {
        pose.position.y += *height - reference;
        graph.set(id, pose);
    }
}
} // namespace

bool has_terrain_anchors(EntityWorld const& graph) {
    bool found = false;
    graph.each<StaticMeshComponent>([&](EntityId, StaticMeshComponent const& mesh) { found |= mesh.anchor_height_m.has_value(); });
    return found;
}

void evaluate_terrain_anchors(EntityWorld& graph, assets::AssetDatabase const& database) {
    for (auto id : graph.entities()) {
        auto const* mesh = graph.try_get<StaticMeshComponent>(id);
        if (mesh && mesh->anchor_height_m) {
            evaluate_anchor(graph, database, id, *mesh->anchor_height_m);
        }
    }
}

void set_terrain_anchor(EntityWorld& graph, assets::AssetDatabase const& database, EntityId prop, EntityId terrain) {
    auto const* asset = entity_mesh(graph, database, prop);
    auto const* target = entity_mesh(graph, database, terrain);
    if (!asset || asset->terrain || (terrain && (!target || !target->terrain))) {
        throw std::invalid_argument("Choose a mesh prop and a placed terrain.");
    }
    auto next = graph;
    auto mesh = next.get<StaticMeshComponent>(prop);
    if (mesh.anchor_height_m) {
        evaluate_anchor(next, database, prop, *mesh.anchor_height_m);
        mesh.anchor_height_m.reset();
    }
    reparent(next, prop, terrain);
    if (terrain) {
        auto const local = next.get<TransformComponent>(prop).position;
        mesh.anchor_height_m = assets::terrain_surface_height(*target->terrain, local.x, local.z);
        if (!mesh.anchor_height_m) {
            throw std::invalid_argument("Move the prop above an uncut part of this terrain first.");
        }
    }
    next.set(prop, std::move(mesh));
    graph = std::move(next);
}

std::size_t terrain_cell_bytes(assets::StaticMeshAsset const& mesh) {
    std::size_t bytes = 0;
    for (auto const& primitive : mesh.primitives) {
        if (!primitive.mesh) {
            throw std::invalid_argument("Missing region geometry.");
        }
        bytes += primitive.mesh->vertices.size() * sizeof(assets::MeshVertex) + primitive.mesh->indices.size() * sizeof(std::uint32_t);
    }
    return bytes;
}

WorldCellIndex index_world_cells(EntityWorld const& graph, assets::AssetDatabase const& database) {
    WorldCellIndex                            index;
    std::unordered_map<EntityId, std::size_t> owners;
    std::optional<EntityTransforms>           transforms;
    for (auto const id : graph.entities()) {
        auto const* component = geometry_component(graph, id);
        if (!component || !component->terrain_region) {
            continue;
        }
        auto const* asset = entity_mesh(graph, database, id);
        if (!asset || !asset->terrain) {
            throw std::invalid_argument("A terrain region requires a native heightfield.");
        }
        if (!transforms) {
            transforms.emplace(graph);
        }
        auto const matrix = transforms->world(transforms->index(id).value());
        auto       bounds = mesh_bounds(*asset->primitives.front().mesh, matrix);
        auto const bytes = terrain_cell_bytes(*asset);
        for (auto const& primitive : asset->primitives) {
            auto const& mesh = *primitive.mesh;
            auto const  box = mesh_bounds(mesh, matrix);
            DirectX::XMStoreFloat3(&bounds.min, DirectX::XMVectorMin(DirectX::XMLoadFloat3(&box.min), DirectX::XMLoadFloat3(&bounds.min)));
            DirectX::XMStoreFloat3(&bounds.max, DirectX::XMVectorMax(DirectX::XMLoadFloat3(&box.max), DirectX::XMLoadFloat3(&bounds.max)));
        }
        owners.emplace(id, index.cells.size());
        index.cells.push_back({id, bounds, bytes, {id}});
    }
    if (!owners.empty()) {
        for (auto id : graph.entities()) {
            if (owners.contains(id)) {
                continue;
            }
            for (auto parent = graph.get<ParentComponent>(id).entity; parent; parent = graph.get<ParentComponent>(parent).entity) {
                if (auto const owner = owners.find(parent); owner != owners.end()) {
                    index.cells[owner->second].members.push_back(id);
                    break;
                }
            }
        }
    }
    return index;
}

WorldCellSelection WorldCellIndex::select(DirectX::XMFLOAT3 focus, std::size_t budget_bytes) const {
    if (!std::isfinite(focus.x) || !std::isfinite(focus.y) || !std::isfinite(focus.z)) {
        throw std::invalid_argument("World cell focus must be finite.");
    }
    struct Candidate {
        WorldCell const* cell;
        double           distance;
    };
    std::vector<Candidate> queue;
    queue.reserve(cells.size());
    for (auto const& cell : cells) {
        auto const& [low, high] = cell.bounds;
        double const x = static_cast<double>(focus.x) - std::clamp(focus.x, low.x, high.x);
        double const z = static_cast<double>(focus.z) - std::clamp(focus.z, low.z, high.z);
        queue.push_back({&cell, x * x + z * z});
    }
    std::ranges::sort(
        queue, [](Candidate a, Candidate b) { return a.distance == b.distance ? a.cell->id < b.cell->id : a.distance < b.distance; });
    WorldCellSelection result;
    for (auto const& [cell, distance] : queue) {
        if (cell->bytes > budget_bytes - result.resident_bytes) {
            result.excluded.insert(cell->members.begin(), cell->members.end());
        } else {
            result.resident_bytes += cell->bytes;
            ++result.resident_cells;
        }
    }
    return result;
}

WorldCellSelection select_world_cells(EntityWorld const& graph, assets::AssetDatabase const& database, DirectX::XMFLOAT3 focus,
                                      std::size_t budget_bytes) {
    return index_world_cells(graph, database).select(focus, budget_bytes);
}
} // namespace tajs::scene
