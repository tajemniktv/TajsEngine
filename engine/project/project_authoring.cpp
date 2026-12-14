#include "engine/project/project_authoring.h"
#include "engine/scene/components.h"

#include <algorithm>
#include <cwchar>
#include <format>
#include <limits>
#include <stdexcept>
#include <tuple>
#include <unordered_set>
#include <utility>

namespace tajs::scene {
bool same_authored_asset(assets::AssetRecord const& left, assets::AssetRecord const& right) {
    return left.name == right.name && left.folder == right.folder && left.source == right.source && left.source_key == right.source_key &&
           left.import_provenance == right.import_provenance && left.shares_payload(right);
}

namespace {
struct SceneReferenceOwner {
    assets::AssetId       id;
    std::string const&    name;
    std::filesystem::path path;
    SceneDocument const*  document;
};

std::uint64_t next_revision(std::uint64_t const revision) {
    if (revision == std::numeric_limits<std::uint64_t>::max()) {
        throw std::overflow_error("Saved revision exhausted.");
    }
    return revision + 1U;
}

void collect_entity_references(SceneReferenceOwner const& draft, assets::AssetId const target, std::vector<ProjectReference>& refs) {
    auto const& world = *draft.document;
    for (auto const entity : world.entities()) {
        auto const add = [&](assets::AssetId const asset, std::string property) {
            if (asset == target) {
                refs.push_back({.kind = ProjectReferenceKind::Scene,
                                .owner = draft.id,
                                .name = draft.name,
                                .path = draft.path,
                                .entity = entity,
                                .entity_name = world.get<NameComponent>(entity).value,
                                .property = std::move(property)});
            }
        };
        if (auto const* composition = world.try_get<LinkedSceneInstance>(entity)) {
            add(composition->source, "Scene source");
            if (composition->source != target && std::ranges::contains(scene_override_references(*composition), target)) {
                add(target, "Scene override");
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
        for_each_authored_component([&]<class T>(AuthoredComponent<T> d) {
            if constexpr (!d.asset_fields().empty()) {
                if (auto const* component = world.try_get<T>(entity)) {
                    for (auto const& [field, member] : d.asset_fields()) {
                        if (component->*member == target) {
                            auto const label = std::is_same_v<T, AnimationPlayerComponent> ? "Animation" : d.label;
                            add(target, std::format("{} {}", label, field));
                        }
                    }
                }
            }
        });
    }
    std::unordered_set<EntityId> terrain_owners;
    for (auto const& instance : world.foliage) {
        if (instance.mesh == target && terrain_owners.insert(instance.terrain).second) {
            refs.push_back({.kind = ProjectReferenceKind::Scene,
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
                                                      assets::AssetDatabase const* draft_assets) {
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
                if (record.kind() == assets::AssetKind::Scene) {
                    if (auto const* scene = record.get<assets::SceneAsset>()) {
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
                if (entry.metadata.kind == assets::AssetKind::Scene) {
                    auto const record = store->load(owner);
                    collect_entity_references({owner, record.name, entry.path, &record.get<assets::SceneAsset>()->graph}, target, result);
                    continue;
                }
                result.push_back({.kind = ProjectReferenceKind::Asset,
                                  .owner = owner,
                                  .name = entry.metadata.name,
                                  .path = entry.path,
                                  .property = std::string(assets::asset_kind_name(entry.metadata.kind))});
            }
        }
    };
    // Draft records and the editor's index are immutable during this lookup.
    // Only the disk-backed path reads manifests under the publication lock.
    if (project != nullptr && !draft_assets) {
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

void write_project_changes(NativeProject& project, assets::AssetDatabase const& before, assets::AssetDatabase const& draft,
                           ProjectAssetRevisions& revisions, std::span<project::NativeDocumentWrite const> documents,
                           AssetDestinations const& destinations) {
    auto&                                  store = project.asset_store();
    std::vector<assets::NativeAssetWrite>  writes;
    std::vector<assets::NativeAssetDelete> deletions;
    if (&before != &draft) {
        for (auto const& asset : draft.records()) {
            auto const* saved = before.find(asset.id);
            if (saved != nullptr && same_authored_asset(asset, *saved) && !destinations.contains(asset.id)) {
                continue;
            }

            auto       record = asset;
            auto const expected = saved != nullptr ? std::optional(revisions.at(asset.id)) : std::nullopt;
            if (auto const prior = revisions.find(asset.id); prior != revisions.end()) {
                record.revision = std::max(record.revision, next_revision(prior->second));
            }
            std::filesystem::path path;
            if (auto it = destinations.find(asset.id); it != destinations.end()) {
                path = it->second;
            } else if (saved != nullptr && (saved->name != record.name || saved->folder != record.folder)) {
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
