#pragma once

#include "engine/assets/asset_database.h"
#include "engine/scene/document.h"

#include <optional>
#include <vector>

namespace tajs::scene {
struct CompositionEntityOrigin {
    EntityId                          entity = 0;
    EntityId                          instance = 0;
    std::vector<CompositionEntityKey> path{};
};

struct ResolvedCompositionGraph {
    EntityWorld                          graph;
    std::vector<CompositionEntityOrigin> origins{};
    std::vector<TerrainFoliageInstance>  foliage{};
};

// Resolves source definitions and sparse overrides without modifying any authored document.
// Source cycles, missing references and identity collisions are explicit errors.
ResolvedCompositionGraph resolve_compositions(EntityWorld const& graph, assets::AssetDatabase const& database);
CompositionEntityOrigin const* composition_origin(ResolvedCompositionGraph const& graph, EntityId entity);
EntityId composition_instance(EntityWorld const& authored, ResolvedCompositionGraph const& resolved, EntityId entity);

EntityId place_composition_instance(EntityWorld& graph, assets::AssetDatabase const& database, assets::AssetId source,
                                    DirectX::XMFLOAT3 position = {}, EntityId parent = 0);

// Apply ordinary edits to a copy of before.graph, then store only local data and explicit
// per-property override intent here. Inherited structural edits require Edit Source or Detach.
bool store_composition_edits(EntityWorld& authored, ResolvedCompositionGraph const& before, EntityWorld const& edited);
bool store_composition_edits(LevelDocument& authored, ResolvedCompositionGraph const& before, LevelDocument const& edited);
bool revert_composition_overrides(EntityWorld& graph, assets::AssetDatabase const& database, EntityId entity);
bool detach_composition_instance(EntityWorld& graph, assets::AssetDatabase const& database, EntityId instance);
bool detach_composition_instance(LevelDocument& level, assets::AssetDatabase const& database, EntityId instance);

// Translate changes to a mounted source projection back to its authored Scene.
bool store_source_context_edits(LevelDocument& source, ResolvedCompositionGraph const& context, LevelDocument const& displayed,
                                LevelDocument const& edited, EntityId placement, assets::AssetDatabase const& database);
} // namespace tajs::scene
