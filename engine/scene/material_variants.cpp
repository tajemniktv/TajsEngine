#include "engine/scene/material_variants.h"

#include "engine/scene/document_validation.h"
#include "engine/scene/world_cells.h"

#include <algorithm>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

namespace tajs::scene {
namespace {
struct VariantMesh {
    EntityId                       entity;
    StaticMeshComponent const*     component;
    assets::StaticMeshAsset const* mesh;
};

std::vector<VariantMesh> descendant_meshes(EntityWorld const& graph, assets::AssetDatabase const& database, EntityId root) {
    if (!graph.contains(root)) {
        throw std::invalid_argument("Select an existing entity for its material variants.");
    }
    std::unordered_multimap<EntityId, EntityId> children;
    graph.each<ParentComponent>([&](EntityId entity, ParentComponent const& parent) { children.emplace(parent.entity, entity); });
    std::vector<EntityId>        pending{root};
    std::unordered_set<EntityId> included;
    while (!pending.empty()) {
        auto const entity = pending.back();
        pending.pop_back();
        if (!included.insert(entity).second) {
            throw std::invalid_argument("Material variants cannot traverse a cyclic hierarchy.");
        }
        auto const [first, last] = children.equal_range(entity);
        for (auto child = first; child != last; ++child) {
            pending.push_back(child->second);
        }
    }
    std::vector<VariantMesh> result;
    for (auto const entity : graph.entities()) {
        if (!included.contains(entity)) {
            continue;
        }
        auto const* component = geometry_component(graph, entity);
        if (!component) {
            continue;
        }
        auto const* mesh = entity_mesh(graph, database, entity);
        // An inspector must remain usable while a broken reference is repaired.
        if (!mesh) {
            continue;
        }
        if (!mesh->variants.empty()) {
            result.push_back({entity, component, mesh});
        }
    }
    return result;
}

assets::AssetId slot_material(std::span<MaterialSlotOverride const> mappings, assets::MaterialSlot const& slot) {
    auto const found = std::ranges::find(mappings, slot.identifier(), &MaterialSlotOverride::slot);
    return found == mappings.end() ? slot.material : found->material;
}

bool matches(VariantMesh const& placed, std::span<MaterialSlotOverride const> mappings) {
    return std::ranges::all_of(placed.mesh->slots, [&](auto const& slot) {
        return slot_material(placed.component->materials, slot) == slot_material(mappings, slot);
    });
}

void publish_variant_surface(EntityWorld& graph, EntityId entity, StaticMeshComponent component) {
    if (graph.has<TerrainComponent>(entity)) {
        graph.patch<TerrainComponent>(entity, [&](auto& value) { value.surface = std::move(component); });
    } else {
        graph.set<StaticMeshComponent>(entity, std::move(component));
    }
}
} // namespace

MaterialVariantOptions material_variant_options(EntityWorld const& graph, assets::AssetDatabase const& database, EntityId root) {
    auto const                           meshes = descendant_meshes(graph, database, root);
    MaterialVariantOptions               result;
    std::unordered_set<std::string_view> seen;
    for (auto const& placed : meshes) {
        for (auto const& variant : placed.mesh->variants) {
            if (seen.insert(variant.key).second) {
                result.choices.push_back({variant.name, variant.key});
            }
        }
    }
    if (std::ranges::all_of(meshes, [](auto const& placed) { return matches(placed, {}); })) {
        return result;
    }
    result.selected_key.reset();
    for (auto const& choice : result.choices) {
        bool matched = true;
        for (auto const& placed : meshes) {
            auto const variant = std::ranges::find(placed.mesh->variants, choice.key, &assets::MaterialVariant::key);
            if (variant != placed.mesh->variants.end() && !matches(placed, variant->materials)) {
                matched = false;
                break;
            }
        }
        if (matched) {
            result.selected_key = choice.key;
            break;
        }
    }
    return result;
}

bool apply_material_variant(EntityWorld& graph, assets::AssetDatabase const& database, EntityId root, std::string_view key) {
    auto const                                            meshes = descendant_meshes(graph, database, root);
    bool                                                  supported = key.empty();
    std::vector<std::pair<EntityId, StaticMeshComponent>> changes;
    for (auto const& placed : meshes) {
        auto const variant = std::ranges::find(placed.mesh->variants, key, &assets::MaterialVariant::key);
        if (!key.empty() && variant == placed.mesh->variants.end()) {
            continue;
        }
        supported = true;
        auto next = *placed.component;
        next.materials = key.empty() ? std::vector<MaterialSlotOverride>{} : variant->materials;
        if (!std::ranges::equal(next.materials, placed.component->materials,
                                [](auto const& a, auto const& b) { return a.slot == b.slot && a.material == b.material; })) {
            changes.emplace_back(placed.entity, std::move(next));
        }
    }
    if (!supported) {
        throw std::invalid_argument("The selected hierarchy has no material variant with that identity.");
    }
    if (changes.empty()) {
        return false;
    }
    auto staged = graph;
    for (auto& [entity, component] : changes) {
        publish_variant_surface(staged, entity, std::move(component));
    }
    validate_authored_graph(staged, database);
    graph = std::move(staged);
    return true;
}
} // namespace tajs::scene
