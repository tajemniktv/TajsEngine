#include "engine/scene/project_authoring.h"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

namespace tajs::scene {
namespace {

bool same_asset(const assets::AssetRecord &left, const assets::AssetRecord &right) {
    return left.name == right.name && left.folder == right.folder && left.source == right.source &&
           left.source_key == right.source_key && left.shares_payload(right);
}

std::uint64_t next_revision(std::uint64_t revision) {
    if (revision == std::numeric_limits<std::uint64_t>::max()) {
        throw std::overflow_error("Saved revision exhausted.");
    }
    return revision + 1;
}

} // namespace

ProjectAssetRevisions project_asset_revisions(const NativeProject &project) {
    const auto entries = project.asset_store().entries();
    ProjectAssetRevisions revisions;
    revisions.reserve(entries.size());
    for (const auto &entry : entries) revisions.emplace(entry.metadata.id, entry.metadata.revision);
    return revisions;
}

NativeLevelSnapshot save_project_level(NativeProject &project, const std::filesystem::path &destination,
                                       SceneDocument document, const NativeLevelSnapshot *opened,
                                       const assets::AssetDatabase &before, const assets::AssetDatabase &draft,
                                       ProjectAssetRevisions &revisions) {
    const auto path = std::filesystem::weakly_canonical(std::filesystem::absolute(destination));
    const auto *expected = opened && opened->path == path ? opened : nullptr;
    const auto stem = path.stem().u8string();
    NativeLevel level{expected ? expected->level.id : assets::new_asset_id(),
                      expected ? expected->level.name : std::string(stem.begin(), stem.end()),
                      expected ? next_revision(expected->level.revision) : 1, std::move(document)};
    auto write = project.level_write(path, level, expected);
    write_project_changes(project, before, draft, revisions, std::span(&write, 1));
    return {std::move(level), std::move(write.path), std::move(write.contents)};
}

void write_project_changes(NativeProject &project, const assets::AssetDatabase &before,
                           const assets::AssetDatabase &draft, ProjectAssetRevisions &revisions,
                           std::span<const assets::NativeDocumentWrite> documents) {
    auto &store = project.asset_store();
    std::vector<assets::NativeAssetWrite> writes;
    std::vector<assets::NativeAssetDelete> deletions;
    if (&before != &draft) {
        for (const auto &asset : draft.records()) {
            const auto *saved = before.find(asset.id);
            if (saved && same_asset(asset, *saved)) continue;

            auto record = asset;
            const auto expected = saved ? std::optional(revisions.at(asset.id)) : std::nullopt;
            if (const auto prior = revisions.find(asset.id); prior != revisions.end()) {
                record.revision = std::max(record.revision, next_revision(prior->second));
            }
            std::filesystem::path path;
            if (saved && (saved->name != record.name || saved->folder != record.folder)) {
                path = store.edited_path(record.id, record.name, record.folder);
            }
            writes.push_back({std::move(record), expected, std::move(path)});
        }
        for (const auto &asset : before.records()) {
            if (!draft.find(asset.id)) deletions.push_back({asset.id, revisions.at(asset.id)});
        }
    }

    std::optional<ProjectAssetRevisions> published_revisions;
    if (!writes.empty()) {
        published_revisions = revisions;
        for (const auto &write : writes) {
            published_revisions->insert_or_assign(write.record.id, write.record.revision);
        }
    }
    std::optional<std::vector<NativeLevelEntry>> saved_levels;
    store.write(writes, documents, deletions, [&](assets::AssetId id) {
        if (!saved_levels) saved_levels = project.levels();
        for (const auto &entry : *saved_levels) {
            if (std::ranges::contains(documents, entry.path, &assets::NativeDocumentWrite::path)) continue;
            if (std::ranges::contains(entry.metadata.dependencies, id)) {
                throw std::runtime_error("An authored level refers to this asset: " + entry.path.string());
            }
        }
    });
    if (published_revisions) revisions.swap(*published_revisions);
}

} // namespace tajs::scene
