#pragma once

#include "engine/assets/asset_database.h"
#include "engine/scene/native_level.h"

namespace tajs::assets
    {
    inline constexpr auto native_bulk_directory_name = L"Bulk";

    struct NativeAssetMetadata
        {
        AssetId                                id;
        AssetKind                              kind;
        std::string                            name;
        std::uint64_t                          revision;
        std::filesystem::path                  source;
        std::string                            source_key;
        std::vector <AssetId>                  dependencies;
        std::optional <CompositionRole>        composition_role;
        std::vector <std::string>              mesh_slots;
        std::vector <scene::MeshSlotReference> slot_references;
        std::optional <ImportProvenance>       import_provenance;
        TextureExtent                          texture_extent;
        };

    std::string         hash_asset_bytes(std::span <const std::uint8_t> bytes);
    NativeAssetMetadata inspect_native_asset(std::string_view json);
    AssetRecord         decode_native_asset(std::string_view json, const std::filesystem::path & project_root);
    // Publishes any required immutable bulk files before returning the manifest to write.
    std::string         encode_native_asset(const AssetRecord & record, const std::filesystem::path & project_root);
    } // namespace tajs::assets
