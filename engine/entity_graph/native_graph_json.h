#pragma once

#include "engine/core/document_json.h"
#include "engine/entity_graph/scene_document.h"

namespace tajs::assets {
// Terrain's native payload implementation shares the asset codec. The entity
// graph owns the enclosing component and only handles the immutable payload.
document_json::Json encode_local_terrain(StaticMeshAsset const& terrain, std::filesystem::path const& project_root);
std::shared_ptr<StaticMeshAsset const> decode_local_terrain(document_json::Json const& payload, std::filesystem::path const& project_root);
std::vector<AssetId> inspect_local_terrain(document_json::Json const& payload);
}

namespace tajs::scene::native_graph_json {
document_json::Json write_sky(ProceduralSkyParameters const& sky);
ProceduralSkyParameters read_sky(document_json::Json const& recipe);
// JSON boundary shared by the Level and asset codecs.
document_json::Json encode(EntityWorld const& graph, std::filesystem::path const& project_root = {});
EntityWorld decode(document_json::Json const& value, std::filesystem::path const& project_root = {});
EntityWorld decode_for_scene_upgrade(document_json::Json const& value, std::filesystem::path const& project_root = {});
GraphReferences inspect(document_json::Json const& value);
// Canonical entity fields are shared with Composition override capture and application.
document_json::Json encode_entity(EntityRecord const& entity);
EntityRecord decode_entity(document_json::Json const& value);
document_json::Json encode_scene_settings(SceneDocument const& document);
void decode_scene_settings(document_json::Json const& value, SceneDocument& document);
void inspect_scene_settings(document_json::Json const& value, std::vector<assets::AssetId>& dependencies);
} // namespace tajs::scene::native_graph_json
