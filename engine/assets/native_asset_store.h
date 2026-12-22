#pragma once

#include "engine/assets/native_asset_codec.h"
#include "engine/assets/catalog.h"
#include "engine/platform/native_file_transaction.h"

#include <functional>
#include <map>
#include <optional>
#include <span>
#include <unordered_map>

namespace tajs::scene {
class NativeProject;
}

namespace tajs::assets {
struct NativeAssetEntry {
    NativeAssetMetadata   metadata;
    std::filesystem::path path;
    // First missing manifest in the dependency closure, including indirect references.
    AssetId     missing_dependency{};
    std::string manifest{};
};

struct NativeAssetWrite {
    AssetRecord record;
    // Omit for create. Updating a registered asset requires its current revision.
    std::optional<std::uint64_t> expected_revision;
    // Project-relative or absolute. Omit to keep the old path or use the first content root.
    std::filesystem::path path;
};

struct NativeAssetDelete {
    AssetId       id;
    std::uint64_t expected_revision = 0;
};

// One project-scoped metadata snapshot. Mutations refresh it and serialize across editor and CLI processes.
// Reopen after external changes. An instance and its returned views belong to one authoring thread.
class NativeAssetStore {
public:
    // The optional discovery catalog includes only dependency-complete records.
    // entries() retains diagnostics for the rest. load_catalog() remains strict.
    NativeAssetStore(std::filesystem::path const& database, std::vector<std::filesystem::path> const& content_roots,
                     std::optional<project::ObjectReader> reader, project::CatalogSnapshot snapshot,
                     AssetDatabase* initial_catalog = nullptr);

    [[nodiscard]] std::span<NativeAssetEntry const> entries() const { return index_.entries; }
    [[nodiscard]] NativeAssetEntry const* find(AssetId id) const;
    [[nodiscard]] AssetDatabase load_catalog() const;
    [[nodiscard]] AssetRecord load(AssetId id) const;
    [[nodiscard]] std::vector<AssetRecord> load_closure(std::span<AssetId const> roots) const;
    [[nodiscard]] std::vector<AssetId> references_to(AssetId id) const;
    [[nodiscard]] std::filesystem::path checked_project_path(std::filesystem::path const& path) const;
    [[nodiscard]] std::filesystem::path asset_folder(std::filesystem::path const& absolute_folder) const;
    [[nodiscard]] std::filesystem::path asset_folder_path(std::filesystem::path const& folder) const;
    // Display only. Authoring still validates destinations against the live filesystem.
    [[nodiscard]] std::filesystem::path catalog_path(AssetRecord const& record) const;
    [[nodiscard]] std::filesystem::path edited_path(AssetId id, std::string_view name, std::filesystem::path const& folder) const;

private:
    friend class scene::NativeProject;

    struct StagedAssets {
        std::vector<std::vector<std::string>>        objects;
        std::vector<AssetRecord>                     records;
        std::vector<project::native_files::FileEdit> files;
    };

    using AssetRelocations = std::vector<std::pair<NativeAssetEntry*, std::filesystem::path>>;

    void refresh_for_write(std::span<NativeAssetWrite const> writes, std::span<NativeAssetDelete const> deletions);
    [[nodiscard]] StagedAssets stage(std::span<NativeAssetWrite const> writes, std::span<NativeAssetDelete const> deletions) const;
    void encode(StagedAssets& staged, project::CatalogWrite& writer) const;
    void publish(project::CatalogWrite& writer, StagedAssets const& staged, std::span<NativeAssetDelete const> deletions);
    [[nodiscard]] AssetRelocations stage_folder_move(std::filesystem::path const& source, std::filesystem::path const& destination);
    void accept_source_move(NativeAssetEntry& entry);
    void accept_folder_move(AssetRelocations& locations);

    void scan(project::CatalogSnapshot snapshot, AssetDatabase* initial_catalog = nullptr);
    [[nodiscard]] std::filesystem::path asset_path(std::filesystem::path const& path) const;
    [[nodiscard]] std::filesystem::path folder_for(std::filesystem::path const& asset) const;
    [[nodiscard]] NativeAssetEntry const& require(AssetId id) const;
    [[nodiscard]] NativeAssetEntry const& require(AssetId id, std::uint64_t expected_revision) const;
    void check_unchanged(AssetId id, std::uint64_t expected_revision) const;
    [[nodiscard]] std::string read_current_manifest(NativeAssetEntry const& entry) const;
    [[nodiscard]] AssetRecord decode_entry(NativeAssetEntry const& entry) const;
    [[nodiscard]] AssetRecord defer_entry(NativeAssetEntry const& entry) const;
    std::optional<project::ObjectReader> reader_;
    std::uint64_t                        generation_{};
    std::vector<std::filesystem::path>   folders_;
    std::filesystem::path                root_;
    std::vector<std::filesystem::path>   content_roots_;
    using Fingerprints = std::unordered_map<AssetId, std::size_t, AssetIdHash>;
    struct Index {
        std::map<std::filesystem::path, AssetId, project::native_files::PathLess> paths;
        std::vector<NativeAssetEntry>                                             entries;
        Fingerprints                                                              fingerprints;
        std::unordered_map<AssetId, std::size_t, AssetIdHash>                     indices;
        std::unordered_map<AssetId, std::vector<AssetId>, AssetIdHash>            incoming;
        void build();
    };
    Index        index_;
    Fingerprints opened_fingerprints_;
};
} // namespace tajs::assets
