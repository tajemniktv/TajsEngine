#pragma once

#include "engine/assets/asset_database.h"
#include "engine/entity_graph/entity_graph.h"

namespace tajs::assets {
struct NativeAssetMetadata {
    AssetId                               id;
    AssetKind                             kind;
    std::string                           name;
    std::uint64_t                         revision;
    std::filesystem::path                 source;
    std::string                           source_key;
    std::vector<AssetId>                  dependencies;
    std::vector<std::string>              mesh_slots;
    std::vector<scene::MeshSlotReference> slot_references;
    std::optional<ImportProvenance>       import_provenance;
    TextureExtent                         texture_extent;
    std::optional<TextureCompression>     texture_compression;
};

std::string hash_asset_bytes(std::span<std::uint8_t const> bytes);
constexpr std::wstring_view native_asset_extension(AssetKind kind) { return kind == AssetKind::Scene ? L".tscene" : L".tasset"; }
std::filesystem::path native_asset_filename(std::string_view name, AssetKind kind);
NativeAssetMetadata inspect_native_asset(std::string_view json);
AssetRecord decode_native_asset(std::string_view json, std::filesystem::path const& project_root);
// Publishes any required immutable bulk files before returning the manifest to write.
std::string encode_native_asset(AssetRecord const& record, std::filesystem::path const& project_root);
// Explicit project upgrade input. Scenes are decoded eagerly so legacy placement data can be migrated.
std::variant<NativeAssetMetadata, AssetRecord>
read_native_asset_for_scene_upgrade(std::string_view json, std::filesystem::path const& project_root, bool scene_path);
} // namespace tajs::assets
