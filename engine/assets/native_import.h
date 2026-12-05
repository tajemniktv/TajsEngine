#pragma once

#include "engine/assets/asset_database.h"
#include "engine/assets/gltf.h"

namespace tajs::assets
    {
    struct ImportSourceFile
        {
        std::filesystem::path path; // Relative to the source document's parent.
        std::string           fingerprint;
        };

    struct NativeImportSource
        {
        std::filesystem::path                  path;
        std::variant <GltfAsset, AssetPayload> payload;
        std::vector <ImportSourceFile>         files;
        std::string                            fingerprint;
        };

    struct NativeImportOptions
        {
        std::filesystem::path            project_root;
        AssetId                          existing{};
        std::optional <ImportSourceMode> mode{};
        bool                             refresh             = false;
        bool                             relink              = false;
        bool                             allow_index_matches = false;
        };

    struct ImportHierarchyReplacement
        {
        AssetId          asset;
        CompositionAsset composition;
        std::string      expected_graph;
        std::string      expected_source;
        };

    struct NativeImportResult
        {
        AssetId                                    asset;
        std::vector <std::string>                  diagnostics;
        std::optional <ImportHierarchyReplacement> replace_hierarchy;
        };

    NativeImportSource read_native_import(
            const std::filesystem::path & source,
            AssetKind                     kind,
            bool                          managed = false
            );
    // Stages and validates a source group. Edited or legacy hierarchies require an explicit second operation.
    NativeImportResult apply_native_import(AssetDatabase & database, NativeImportSource source, const NativeImportOptions & options);
    void               replace_imported_hierarchy(AssetDatabase & database, ImportHierarchyReplacement replacement);

    // IDs are in GltfAsset::mesh_sources order. Empty entries represent unused source meshes.
    std::vector <AssetId> import_gltf_assets(
            AssetDatabase &               database,
            const std::filesystem::path & source,
            const GltfAsset &             gltf,
            bool                          reimport = false
            );
    AssetId import_gltf_composition(
            AssetDatabase &               database,
            const std::filesystem::path & source,
            const GltfAsset &             gltf,
            bool                          reimport = false
            );

    // Source decoding happens before any database change. A reimport keeps authored import settings.
    AssetPayload read_texture_source(const std::filesystem::path & source, AssetKind kind);
    AssetId      import_texture_asset(
            AssetDatabase &               database,
            const std::filesystem::path & source,
            AssetPayload                  payload,
            bool                          reimport = false
            );
    } // namespace tajs::assets
