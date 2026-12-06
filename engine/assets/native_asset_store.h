#pragma once

#include "engine/assets/native_asset_codec.h"

#include <functional>
#include <optional>
#include <span>
#include <unordered_map>

namespace tajs::assets
    {
    struct NativeAssetEntry
        {
        NativeAssetMetadata   metadata;
        std::filesystem::path path;
        };

    struct NativeAssetWrite
        {
        AssetRecord                   record;
        // Omit for create. Updating a registered asset requires its current revision.
        std::optional <std::uint64_t> expected_revision;
        // Project-relative or absolute. Omit to keep the old path or use the first content root.
        std::filesystem::path         path;
        };

    struct NativeDocumentWrite
        {
        std::filesystem::path       path;
        // Omit for create. An empty existing file must be specified as an empty string.
        std::optional <std::string> expected_contents;
        std::string                 contents;
        };

    struct NativeAssetDelete
        {
        AssetId       id;
        std::uint64_t expected_revision = 0;
        };

    // One project-scoped metadata snapshot. Mutations refresh it and serialize across editor and CLI processes.
    // Call rebuild after external changes. An instance and its returned views belong to one authoring thread.
    class NativeAssetStore
        {
        public:
            NativeAssetStore(std::filesystem::path const & project_root, std::vector <std::filesystem::path> const & content_roots);

            void                               rebuild();
            void                               with_read_lock(std::function <void()> const & read) const;
            [[nodiscard]] std::span <NativeAssetEntry const> entries() const { return entries_; }
            [[nodiscard]] NativeAssetEntry const *           find(AssetId id) const;
            [[nodiscard]] AssetDatabase                      load_catalog() const;
            [[nodiscard]] AssetRecord                        load(AssetId id) const;
            [[nodiscard]] std::vector <AssetRecord>          load_closure(std::span <AssetId const> roots) const;
            [[nodiscard]] std::vector <AssetId>              references_to(AssetId id) const;
            [[nodiscard]] std::filesystem::path              edited_path(AssetId id, std::string_view name, std::filesystem::path const & folder) const;

            // Check saved documents outside the batch under the same lock used to publish the batch.
            void write(
                    std::span <NativeAssetWrite const>                      assets,
                    std::span <NativeDocumentWrite const>                   documents                 = {},
                    std::span <NativeAssetDelete const>                     deletions                 = {},
                    std::function <void(AssetId)> const &                   check_external_references = {},
                    std::function <void(AssetId, std::string_view)> const & check_external_slots      = {}
                    );
            void    rename(AssetId id, std::uint64_t expected_revision, std::string name);
            void    move(AssetId id, std::uint64_t expected_revision, std::filesystem::path const & destination_folder);
            AssetId duplicate(AssetId id, std::uint64_t expected_revision, std::string name);
            // The caller can check level references while the project write lock is held.
            void    erase(
                    AssetId                               id,
                    std::uint64_t                         expected_revision,
                    std::function <void(AssetId)> const & check_external_references = {}
                    );

        private:
            void                     scan();
            [[nodiscard]] std::filesystem::path    asset_path(std::filesystem::path const & path) const;
            [[nodiscard]] std::filesystem::path    folder_for(std::filesystem::path const & asset) const;
            [[nodiscard]] NativeAssetEntry const & require(AssetId id) const;
            [[nodiscard]] NativeAssetEntry const & require(AssetId id, std::uint64_t expected_revision) const;
            void                     check_unchanged(AssetId id, std::uint64_t expected_revision) const;
            [[nodiscard]] std::string              read_current_manifest(NativeAssetEntry const & entry) const;
            [[nodiscard]] AssetRecord              decode_entry(NativeAssetEntry const & entry) const;
            [[nodiscard]] AssetRecord              defer_entry(NativeAssetEntry const & entry) const;
            void                     write_locked(
                    std::span <NativeAssetWrite const>                      assets,
                    std::span <NativeDocumentWrite const>                   documents,
                    std::span <NativeAssetDelete const>                     deletions                 = {},
                    std::function <void(AssetId)> const &                   check_external_references = {},
                    std::function <void(AssetId, std::string_view)> const & check_external_slots      = {}
                    );

            std::filesystem::path                                            root_;
            std::vector <std::filesystem::path>                              content_roots_;
            std::vector <NativeAssetEntry>                                   entries_;
            std::unordered_map <AssetId, std::size_t, AssetIdHash>           indices_;
            std::unordered_map <AssetId, std::vector <AssetId>, AssetIdHash> incoming_;
            std::unordered_map <AssetId, std::size_t, AssetIdHash>           fingerprints_;
            std::unordered_map <AssetId, std::size_t, AssetIdHash>           opened_fingerprints_;
        };
    } // namespace tajs::assets
