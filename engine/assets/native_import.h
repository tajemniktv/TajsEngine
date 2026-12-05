#pragma once

#include "engine/assets/asset_database.h"
#include "engine/assets/gltf.h"

namespace tajs::assets {

// IDs are in GltfAsset::mesh_sources order. Empty entries represent unused source meshes.
std::vector<AssetId> import_gltf_assets(AssetDatabase &database, const std::filesystem::path &source,
                                       const GltfAsset &gltf, bool reimport = false);
AssetId import_gltf_composition(AssetDatabase &database, const std::filesystem::path &source,
                           const GltfAsset &gltf, bool reimport = false);

// Source decoding happens before any database change. A reimport keeps authored import settings.
AssetPayload read_texture_source(const std::filesystem::path &source, AssetKind kind);
AssetId import_texture_asset(AssetDatabase &database, const std::filesystem::path &source, AssetPayload payload,
                             bool reimport = false);

} // namespace tajs::assets
