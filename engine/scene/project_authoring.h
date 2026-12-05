#pragma once

#include "engine/scene/native_project.h"

#include <cstdint>
#include <span>
#include <unordered_map>

namespace tajs::scene
    {
    enum class ProjectReferenceKind { Asset, Level };

    struct ProjectReference
        {
        ProjectReferenceKind  kind;
        assets::AssetId       owner;
        std::string           name;
        std::filesystem::path path;
        EntityId              entity = 0;
        };

    struct ProjectLevelDraft
        {
        assets::AssetId       id;
        std::string           name;
        std::filesystem::path path;
        const LevelDocument * document;
        };

    // Closed Levels produce one result per document. An open draft replaces its saved
    // Level and produces an entry per entity. A supplied catalog is the current asset draft.
    std::vector <ProjectReference> find_project_references(
            const NativeProject *               project,
            assets::AssetId                     target,
            const assets::AssetDatabase *       draft_assets     = nullptr,
            const LevelDocument *               draft_level      = nullptr,
            const std::filesystem::path &       draft_level_path = {},
            std::span <const ProjectLevelDraft> other_drafts     = {}
            );

    using ProjectAssetRevisions = std::unordered_map <assets::AssetId, std::uint64_t, assets::AssetIdHash>;

    // Capture revisions from the same project snapshot that supplied the saved draft.
    ProjectAssetRevisions project_asset_revisions(const NativeProject & project);

    struct PreparedLevelSave
        {
        NativeLevel                 level;
        assets::NativeDocumentWrite write;

        NativeLevelSnapshot take_snapshot();
        };

    PreparedLevelSave prepare_level_save(
            const NativeProject &         project,
            const std::filesystem::path & destination,
            LevelDocument                 document,
            const NativeLevelSnapshot *   opened
            );

    // An in-place save advances the revision and retains identity. A new path creates a new Level.
    NativeLevelSnapshot save_project_level(
            NativeProject &                               project,
            const std::filesystem::path &                 destination,
            LevelDocument                                 document,
            const NativeLevelSnapshot *                   opened,
            const assets::AssetDatabase &                 before,
            const assets::AssetDatabase &                 draft,
            ProjectAssetRevisions &                       revisions,
            std::span <const assets::NativeDocumentWrite> extra_documents = {}
            );

    // The databases may be full catalogs or a matching saved/draft subset. Omitted saved assets are removed.
    // Prepare level documents with NativeProject::level_write so their paths and dependencies are validated.
    // Keep revisions across saves, including deletions, while the authoring host retains undo snapshots.
    void write_project_changes(
            NativeProject &                               project,
            const assets::AssetDatabase &                 before,
            const assets::AssetDatabase &                 draft,
            ProjectAssetRevisions &                       revisions,
            std::span <const assets::NativeDocumentWrite> documents = {}
            );
    } // namespace tajs::scene
