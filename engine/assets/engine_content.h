#pragma once

#include "engine/assets/asset_database.h"
#include "engine/assets/primitive_mesh.h"

namespace tajs::assets {
// Content revisions are part of the identity. Never recycle a published ID.
inline constexpr std::uint64_t engine_content_namespace = 0x54414a53454e0001ULL;
inline constexpr AssetId       engine_material_id{engine_content_namespace, 0x8001000000000001ULL};
inline constexpr AssetId       engine_white_id{engine_content_namespace, 0x8001000000000002ULL};

constexpr bool reserved_engine_id(AssetId id) { return id.high == engine_content_namespace; }
AssetId engine_primitive_id(PrimitiveKind kind);
std::span<AssetRecord const> engine_content();
AssetRecord const* engine_asset(AssetId id);
} // namespace tajs::assets
