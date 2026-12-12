#pragma once

#include "engine/assets/asset_database.h"
#include "engine/scene/document.h"

namespace tajs::scene {
struct StaticMeshPlacement {
    assets::StaticMeshAsset const& mesh;
    std::vector<assets::AssetId>   materials;
};

StaticMeshPlacement resolve_static_mesh_placement(EntityRecord const& entity, assets::AssetDatabase const& database);
StaticMeshPlacement resolve_static_mesh_placement(EntityId entity, StaticMeshComponent const& component,
                                                  assets::AssetDatabase const& database, assets::StaticMeshAsset const* local = nullptr);
void validate_entity_asset_types(EntityWorld const& world, EntityId entity, assets::AssetDatabase const& database);
void validate_authored_graph(EntityWorld const& graph, assets::AssetDatabase const& database);
enum class SceneValidation { Stored, Edit };
void validate_authored_scene(SceneDocument const& level, assets::AssetDatabase const& database,
                             SceneValidation purpose = SceneValidation::Stored);
bool asset_edit_affects_graph_validation(assets::AssetRecord const& before, assets::AssetRecord const& after);
bool same_render_inputs(EntityWorld const& first, EntityWorld const& second);
bool same_render_inputs(SceneDocument const& first, SceneDocument const& second);
} // namespace tajs::scene
