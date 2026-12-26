#pragma once

#include "engine/assets/asset_database.h"
#include "engine/scene/document.h"

#include <optional>
#include <vector>

namespace tajs::scene {
struct SceneEntityOrigin {
    EntityId                    entity = 0;
    EntityId                    instance = 0;
    std::vector<SceneEntityKey> path{};
};

struct UnresolvedSceneSource {
    EntityId        instance = 0;
    assets::AssetId source{};
};

struct ResolvedSceneGraph {
    EntityWorld                         graph;
    std::vector<SceneEntityOrigin>      origins{};
    std::vector<TerrainFoliageInstance> foliage{};
    // Missing members are retained in the authored Scene for repair or a future
    // source revision. Do not select a replacement based on name or ordering.
    std::vector<SceneEntityAddress> unresolved{};
    // A nested edit belongs to its source. Retain the first owner to repair
    // for each affected placement, separate from the local repair commands.
    std::vector<UnresolvedSceneSource> unresolved_sources{};
};

// Resolves source definitions and sparse overrides without modifying any authored document.
// Source cycles, missing references and identity collisions are explicit errors.
ResolvedSceneGraph resolve_scene_instances(EntityWorld const& graph, assets::AssetDatabase const& database);
// Check the targets of live overrides and bindings before saving a subset of Scene drafts.
bool loses_scene_edit_targets(EntityWorld const& graph, assets::AssetDatabase const& draft, assets::AssetDatabase const& prospective);
// Create one independent World, preserving Scene selectors and combining root and linked foliage.
SceneDocument instantiate_scene(SceneDocument const& root, assets::AssetDatabase const& database);
bool needs_scene_resolution(EntityWorld const& world);
SceneEntityOrigin const* scene_origin(ResolvedSceneGraph const& graph, EntityId entity);
EntityId scene_instance(EntityWorld const& authored, ResolvedSceneGraph const& resolved, EntityId entity);

EntityId place_scene_instance(EntityWorld& graph, assets::AssetDatabase const& database, assets::AssetId source,
                              DirectX::XMFLOAT3 position = {}, EntityId parent = 0);

// Apply ordinary edits to a copy of before.graph, then store only local data and explicit
// per-property override intent here. Inherited structural edits require Edit Source or Detach.
bool store_scene_edits(EntityWorld& authored, ResolvedSceneGraph const& before, EntityWorld const& edited);
bool store_scene_edits(SceneDocument& authored, ResolvedSceneGraph const& before, SceneDocument const& edited);
bool revert_scene_overrides(EntityWorld& graph, assets::AssetDatabase const& database, EntityId entity, std::string_view property = {});
bool repair_scene_member(EntityWorld& graph, assets::AssetDatabase const& database, SceneEntityAddress const& missing,
                         EntityId replacement);
bool detach_scene_instance(EntityWorld& graph, assets::AssetDatabase const& database, EntityId instance);
bool detach_scene_instance(SceneDocument& level, assets::AssetDatabase const& database, EntityId instance);
// Stage the containing Scene and every incoming reference as a single project edit.
std::vector<std::pair<assets::AssetId, SceneDocument>> detach_scene_instance(assets::AssetDatabase const& database, assets::AssetId scene,
                                                                             EntityId instance);

// Translate changes to a mounted source projection back to its authored Scene.
bool store_source_context_edits(SceneDocument& source, ResolvedSceneGraph const& context, SceneDocument const& displayed,
                                SceneDocument const& edited, EntityId placement, assets::AssetDatabase const& database);
} // namespace tajs::scene
