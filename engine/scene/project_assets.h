#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>

namespace tajs::assets {
struct GltfAsset;
}

namespace tajs::scene {

using AssetId = std::uint64_t;

struct ProjectAsset {
    AssetId id;
    std::filesystem::path source;

    bool operator==(const ProjectAsset &) const = default;
};

struct Project;
struct SceneDocument;

std::filesystem::path canonical_asset_source(const std::filesystem::path &source);
AssetId register_project_asset(Project &project, const std::filesystem::path &source);
void validate_project_assets(const Project &project);

// Replaces geometry and inherited material properties on all matching entities.
// Throws before changing the document if any source primitive can no longer be resolved.
std::size_t reimport_mesh_asset(SceneDocument &document, const std::filesystem::path &source,
                                const assets::GltfAsset &imported);

} // namespace tajs::scene
