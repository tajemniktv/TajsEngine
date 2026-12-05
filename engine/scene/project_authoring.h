#pragma once

#include "engine/scene/native_project.h"

#include <cstdint>
#include <span>
#include <unordered_map>

namespace tajs::scene {

using ProjectAssetRevisions = std::unordered_map<assets::AssetId, std::uint64_t, assets::AssetIdHash>;

// Capture revisions from the same project snapshot that supplied the saved draft.
ProjectAssetRevisions project_asset_revisions(const NativeProject &project);

// An in-place save advances the revision and retains identity. A new path creates a new Level.
NativeLevelSnapshot save_project_level(NativeProject &project, const std::filesystem::path &destination,
                                       SceneDocument document, const NativeLevelSnapshot *opened,
                                       const assets::AssetDatabase &before, const assets::AssetDatabase &draft,
                                       ProjectAssetRevisions &revisions);

// The databases may be full catalogs or a matching saved/draft subset. Omitted saved assets are removed.
// Prepare level documents with NativeProject::level_write so their paths and dependencies are validated.
// Keep revisions across saves, including deletions, while the authoring host retains undo snapshots.
void write_project_changes(NativeProject &project, const assets::AssetDatabase &before,
                           const assets::AssetDatabase &draft, ProjectAssetRevisions &revisions,
                           std::span<const assets::NativeDocumentWrite> documents = {});

} // namespace tajs::scene
