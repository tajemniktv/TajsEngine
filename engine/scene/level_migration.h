#pragma once

#include "engine/assets/asset_database.h"
#include "engine/assets/primitive_mesh.h"
#include "engine/scene/document.h"

namespace tajs::scene {

assets::AssetId ensure_primitive_asset(assets::AssetDatabase &database, assets::PrimitiveKind kind);
void promote_level_defaults(SceneDocument &document);
void migrate_composition_entities(SceneDocument &document, assets::AssetDatabase &database);
void migrate_level_entities(SceneDocument &document, assets::AssetDatabase &database);

} // namespace tajs::scene
