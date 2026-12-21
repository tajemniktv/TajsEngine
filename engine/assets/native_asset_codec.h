#pragma once
#include "engine/core/object_access.h"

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
void bind_import_snapshot(ImportSnapshot&, project::ObjectAccess const&);
NativeAssetMetadata inspect_native_asset(std::string_view json, std::string* summary = nullptr);
NativeAssetMetadata read_asset_summary(std::string_view text);
AssetRecord decode_native_asset(std::string_view json, project::ObjectAccess const& project_root);
std::string encode_native_asset(AssetRecord const& record, project::ObjectAccess const& project_root);
} // namespace tajs::assets
