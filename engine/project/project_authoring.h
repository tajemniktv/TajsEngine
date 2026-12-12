#pragma once

#include "engine/project/native_project.h"

#include <cstdint>
#include <span>
#include <unordered_map>

namespace tajs::scene {
enum class ProjectReferenceKind { Asset, Scene };

struct ProjectReference {
    ProjectReferenceKind  kind;
    assets::AssetId       owner;
    std::string           name;
    std::filesystem::path path;
    EntityId              entity = 0;
    std::string           entity_name{};
    std::string           property{};
};

std::vector<ProjectReference> find_project_references(NativeProject const* project, assets::AssetId target,
                                                      assets::AssetDatabase const* draft_assets = nullptr);

using ProjectAssetRevisions = std::unordered_map<assets::AssetId, std::uint64_t, assets::AssetIdHash>;

[[nodiscard]] bool same_authored_asset(assets::AssetRecord const& left, assets::AssetRecord const& right);

// Capture revisions from the same project snapshot that supplied the saved draft.
ProjectAssetRevisions project_asset_revisions(NativeProject const& project);

using AssetDestinations = std::unordered_map<assets::AssetId, std::filesystem::path, assets::AssetIdHash>;

void write_project_changes(NativeProject& project, assets::AssetDatabase const& before, assets::AssetDatabase const& draft,
                           ProjectAssetRevisions& revisions, std::span<project::NativeDocumentWrite const> documents = {},
                           AssetDestinations const& destinations = {});
} // namespace tajs::scene
