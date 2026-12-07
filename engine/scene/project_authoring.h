#pragma once

#include "engine/scene/native_project.h"

#include <cstdint>
#include <span>
#include <unordered_map>

namespace tajs::scene {
enum class ProjectReferenceKind { Asset, Level };

struct ProjectReference {
    ProjectReferenceKind  kind;
    assets::AssetId       owner;
    std::string           name;
    std::filesystem::path path;
    EntityId              entity = 0;
    std::string           entity_name{};
    std::string           property{};
};

struct ProjectLevelDraft {
    assets::AssetId       id;
    std::string           name;
    std::filesystem::path path;
    LevelDocument const*  document;
};

// An open draft replaces its saved Level. Level results identify each authored field and entity.
// A supplied catalog is the current asset draft. Asset owners come from indexed metadata.
std::vector<ProjectReference> find_project_references(NativeProject const* project, assets::AssetId target,
                                                      assets::AssetDatabase const*       draft_assets = nullptr,
                                                      std::span<ProjectLevelDraft const> drafts = {});

using ProjectAssetRevisions = std::unordered_map<assets::AssetId, std::uint64_t, assets::AssetIdHash>;

[[nodiscard]] bool same_authored_asset(assets::AssetRecord const& left, assets::AssetRecord const& right);

// Capture revisions from the same project snapshot that supplied the saved draft.
ProjectAssetRevisions project_asset_revisions(NativeProject const& project);

struct PreparedLevelSave {
    NativeLevel                 level;
    assets::NativeDocumentWrite write;

    NativeLevelSnapshot take_snapshot();
};

PreparedLevelSave prepare_level_save(NativeProject const& project, std::filesystem::path const& destination, LevelDocument document,
                                     NativeLevelSnapshot const* opened, assets::AssetId new_id = {});

// Relocation preserves the Level identity and advances its revision. A path-only move keeps the name.
PreparedLevelSave prepare_level_relocation(NativeProject const& project, NativeLevelSnapshot const& source,
                                           std::filesystem::path const& destination, std::optional<std::string> name = {});
PreparedLevelSave prepare_level_duplicate(NativeProject const& project, NativeLevelSnapshot const& source,
                                          std::filesystem::path const& destination, std::optional<std::string> name = {});
void delete_project_level(NativeProject& project, NativeLevelSnapshot const& source, assets::AssetId new_startup = {});

// An in-place save advances the revision and retains identity. A new path creates a new Level.
NativeLevelSnapshot save_project_level(NativeProject& project, std::filesystem::path const& destination, LevelDocument document,
                                       NativeLevelSnapshot const* opened, assets::AssetDatabase const& before,
                                       assets::AssetDatabase const& draft, ProjectAssetRevisions& revisions,
                                       std::span<assets::NativeDocumentWrite const> extra_documents = {});

// The databases may be full catalogs or a matching saved/draft subset. Omitted saved assets are removed.
// Prepare level documents with NativeProject::level_write so their paths and dependencies are validated.
// Keep revisions across saves, including deletions, while the authoring host retains undo snapshots.
void write_project_changes(NativeProject& project, assets::AssetDatabase const& before, assets::AssetDatabase const& draft,
                           ProjectAssetRevisions& revisions, std::span<assets::NativeDocumentWrite const> documents = {});
} // namespace tajs::scene
