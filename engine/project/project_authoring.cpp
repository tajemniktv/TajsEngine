#include "engine/project/project_authoring.h"
#include "engine/scene/components.h"

#include <algorithm>
#include <cwchar>
#include <limits>
#include <stdexcept>
#include <tuple>
#include <unordered_set>
#include <utility>

namespace tajs::scene {
bool same_authored_asset(assets::AssetRecord const& left, assets::AssetRecord const& right) {
    return left.name == right.name && left.folder == right.folder && left.source == right.source && left.source_key == right.source_key &&
           left.import_provenance == right.import_provenance && left.scene_document == right.scene_document && left.shares_payload(right);
}

namespace {
bool same_path(std::filesystem::path const& left, std::filesystem::path const& right) { return _wcsicmp(left.c_str(), right.c_str()) == 0; }

std::string path_text(std::filesystem::path const& path) {
    auto const text = path.generic_u8string();
    return {text.begin(), text.end()};
}

std::uint64_t next_revision(std::uint64_t const revision) {
    if (revision == std::numeric_limits<std::uint64_t>::max()) {
        throw std::overflow_error("Saved revision exhausted.");
    }
    return revision + 1U;
}

void collect_entity_references(ProjectLevelDraft const& draft, assets::AssetId const target, std::vector<ProjectReference>& refs) {
    auto const& world = *draft.document;
    for (auto const entity : world.entities()) {
        auto const add = [&](assets::AssetId const asset, std::string property) {
            if (asset == target) {
                refs.push_back({.kind = ProjectReferenceKind::Level,
                                .owner = draft.id,
                                .name = draft.name,
                                .path = draft.path,
                                .entity = entity,
                                .entity_name = world.get<NameComponent>(entity).value,
                                .property = std::move(property)});
            }
        };
        if (auto const* composition = world.try_get<CompositionInstance>(entity)) {
            add(composition->source, "Composition source");
            if (composition->source != target && std::ranges::contains(entity_asset_references(world.record(entity)), target)) {
                add(target, "Composition override");
            }
        }
        if (auto const* mesh = geometry_component(world, entity)) {
            auto const* terrain = world.try_get<TerrainComponent>(entity);
            add(mesh->mesh, terrain ? "Terrain data" : "Static Mesh");
            for (auto const& material : mesh->materials) {
                if (material.material == target) {
                    add(material.material, "Material slot " + material.slot);
                }
            }
            if (terrain && terrain->local && std::ranges::contains(assets::terrain_data_references(*terrain->local), target)) {
                add(target, "Local terrain material");
            }
        }
        if (auto const* animation = world.try_get<AnimationPlayerComponent>(entity)) {
            add(animation->source, "Animation source");
        }
        if (auto const* environment = world.try_get<Environment>(entity)) {
            add(environment->texture, "Environment texture");
        }
        if (auto const* collider = world.try_get<ColliderComponent>(entity)) {
            add(collider->mesh, "Collider mesh");
        }
    }
    std::unordered_set<EntityId> terrain_owners;
    for (auto const& instance : world.foliage) {
        if (instance.mesh == target && terrain_owners.insert(instance.terrain).second) {
            refs.push_back({.kind = ProjectReferenceKind::Level,
                            .owner = draft.id,
                            .name = draft.name,
                            .path = draft.path,
                            .entity = instance.terrain,
                            .entity_name = world.get<NameComponent>(instance.terrain).value,
                            .property = "Terrain foliage"});
        }
    }
}
} // namespace

std::vector<ProjectReference> find_project_references(NativeProject const* project, assets::AssetId const target,
                                                      assets::AssetDatabase const*       draft_assets,
                                                      std::span<ProjectLevelDraft const> drafts) {
    std::vector<ProjectReference> result;
    if (!target) {
        return result;
    }
    auto const index = [&] {
        auto const* store = project != nullptr ? &project->asset_store() : nullptr;
        if (draft_assets != nullptr) {
            for (auto const owner : draft_assets->references_to(target)) {
                auto const& record = *draft_assets->find(owner);
                auto const* saved = store != nullptr ? store->find(owner) : nullptr;
                if (record.scene_document) {
                    if (auto const* scene = record.get<assets::CompositionAsset>()) {
                        collect_entity_references({record.id, record.name, saved ? saved->path : std::filesystem::path{}, &scene->graph},
                                                  target, result);
                    }
                    continue;
                }
                result.push_back({.kind = ProjectReferenceKind::Asset,
                                  .owner = owner,
                                  .name = record.name,
                                  .path = saved != nullptr ? saved->path : std::filesystem::path{},
                                  .property = std::string(assets::asset_kind_name(record.kind()))});
            }
        } else if (store != nullptr) {
            for (auto const owner : store->references_to(target)) {
                auto const& entry = *store->find(owner);
                if (entry.metadata.scene_document) {
                    continue;
                }
                result.push_back({.kind = ProjectReferenceKind::Asset,
                                  .owner = owner,
                                  .name = entry.metadata.name,
                                  .path = entry.path,
                                  .property = std::string(assets::asset_kind_name(entry.metadata.kind))});
            }
        }
        if (project != nullptr) {
            for (auto const& level : project->levels()) {
                if ((draft_assets && is_native_scene(level.path)) || !std::ranges::contains(level.metadata.dependencies, target) ||
                    std::ranges::any_of(
                        drafts, [&](auto const& draft) { return draft.id == level.metadata.id || same_path(draft.path, level.path); })) {
                    continue;
                }
                auto const snapshot = project->read_level(level.path);
                collect_entity_references({level.metadata.id, level.metadata.name, level.path, &snapshot.level.document}, target, result);
            }
        }
        for (auto const& draft : drafts) {
            collect_entity_references(draft, target, result);
        }
    };
    if (project != nullptr) {
        project->asset_store().with_read_lock(index);
    } else {
        index();
    }
    std::ranges::sort(result, [](ProjectReference const& left, ProjectReference const& right) {
        return std::tie(left.kind, left.name, left.owner, left.entity, left.property) <
               std::tie(right.kind, right.name, right.owner, right.entity, right.property);
    });
    return result;
}

ProjectAssetRevisions project_asset_revisions(NativeProject const& project) {
    auto const            entries = project.asset_store().entries();
    ProjectAssetRevisions revisions;
    revisions.reserve(entries.size());
    for (auto const& entry : entries) {
        static_cast<void>(revisions.emplace(entry.metadata.id, entry.metadata.revision));
    }
    return revisions;
}

NativeLevelSnapshot PreparedLevelSave::take_snapshot() {
    return {.level = std::move(level), .path = std::move(write.path), .contents = std::move(write.contents)};
}

PreparedLevelSave prepare_level_relocation(NativeProject const& project, NativeLevelSnapshot const& source,
                                           std::filesystem::path const& destination, std::optional<std::string> name) {
    auto level = source.level;
    if (name) {
        level.name = std::move(*name);
    }
    level.revision = next_revision(source.level.revision);
    project::NativeDocumentWrite write{.path = project.checked_level_path(destination),
                                       .expected_contents = source.contents,
                                       .contents = encode_native_level(level, project.path().parent_path()),
                                       .previous_path = project.checked_level_path(source.path)};
    return {.level = std::move(level), .write = std::move(write)};
}

PreparedLevelSave prepare_level_duplicate(NativeProject const& project, NativeLevelSnapshot const& source,
                                          std::filesystem::path const& destination, std::optional<std::string> name) {
    auto const path = project.checked_level_path(destination);
    auto       level = source.level;
    level.id = assets::new_asset_id();
    level.revision = 1U;
    level.name = name.value_or(path_text(path.stem()));
    auto write = project.level_write(path, level);
    write.previous_path = project.checked_level_path(source.path);
    write.expected_contents = source.contents;
    write.copy_source = true;
    return {.level = std::move(level), .write = std::move(write)};
}

PreparedLevelSave prepare_level_save(NativeProject const& project, std::filesystem::path const& destination, LevelDocument document,
                                     NativeLevelSnapshot const* opened, assets::AssetId const new_id) {
    auto const  path = project.checked_level_path(destination);
    auto const* expected = opened && same_path(opened->path, path) ? opened : nullptr;
    auto const  stem = path.stem().u8string();
    NativeLevel level{.id = expected != nullptr ? expected->level.id
                            : new_id            ? new_id
                                                : assets::new_asset_id(),
                      .name = expected != nullptr ? expected->level.name : std::string(stem.begin(), stem.end()),
                      .revision = expected != nullptr ? next_revision(expected->level.revision) : 1U,
                      .document = std::move(document)};
    auto        write = project.level_write(path, level, expected);
    return {.level = std::move(level), .write = std::move(write)};
}

NativeLevelSnapshot save_project_level(NativeProject& project, std::filesystem::path const& destination, LevelDocument document,
                                       NativeLevelSnapshot const* opened, assets::AssetDatabase const& before,
                                       assets::AssetDatabase const& draft, ProjectAssetRevisions& revisions,
                                       std::span<project::NativeDocumentWrite const> extra_documents) {
    auto prepared = prepare_level_save(project, destination, std::move(document), opened);
    if (extra_documents.empty()) {
        write_project_changes(project, before, draft, revisions, std::span(&prepared.write, 1U));
    } else {
        std::vector<project::NativeDocumentWrite> documents(extra_documents.begin(), extra_documents.end());
        documents.push_back(prepared.write);
        write_project_changes(project, before, draft, revisions, documents);
    }
    return prepared.take_snapshot();
}

void write_project_changes(NativeProject& project, assets::AssetDatabase const& before, assets::AssetDatabase const& draft,
                           ProjectAssetRevisions& revisions, std::span<project::NativeDocumentWrite const> documents) {
    auto&                                  store = project.asset_store();
    std::vector<assets::NativeAssetWrite>  writes;
    std::vector<assets::NativeAssetDelete> deletions;
    if (&before != &draft) {
        for (auto const& asset : draft.records()) {
            auto const* saved = before.find(asset.id);
            if (saved != nullptr && same_authored_asset(asset, *saved)) {
                continue;
            }

            auto       record = asset;
            auto const expected = saved != nullptr ? std::optional(revisions.at(asset.id)) : std::nullopt;
            if (auto const prior = revisions.find(asset.id); prior != revisions.end()) {
                record.revision = std::max(record.revision, next_revision(prior->second));
            }
            std::filesystem::path path;
            if (saved != nullptr && (saved->name != record.name || saved->folder != record.folder)) {
                path = store.edited_path(record.id, record.name, record.folder);
            }
            writes.push_back({.record = std::move(record), .expected_revision = expected, .path = std::move(path)});
        }
        for (auto const& asset : before.records()) {
            if (draft.find(asset.id) == nullptr) {
                deletions.push_back({.id = asset.id, .expected_revision = revisions.at(asset.id)});
            }
        }
    }

    std::optional<ProjectAssetRevisions> published_revisions;
    if (!writes.empty()) {
        published_revisions = revisions;
        for (auto const& write : writes) {
            static_cast<void>(published_revisions->insert_or_assign(write.record.id, write.record.revision));
        }
    }
    project.write(writes, documents, deletions);
    if (published_revisions) {
        revisions.swap(*published_revisions);
    }
}
} // namespace tajs::scene
