#pragma once

#include "engine/assets/asset_database.h"
#include "engine/assets/primitive_mesh.h"

namespace tajs::scene {
// Built-in identities are ordinary native asset IDs, independent of display names and folders.
inline constexpr assets::AssetId default_material_asset_id{0xbd12e3b07345561bULL, 0xaac2f6871ca274cfULL};
assets::AssetId primitive_asset_id(assets::PrimitiveKind kind);
assets::AssetId ensure_default_material_asset(assets::AssetDatabase& database);
assets::AssetId ensure_primitive_asset(assets::AssetDatabase& database, assets::PrimitiveKind kind);
} // namespace tajs::scene
