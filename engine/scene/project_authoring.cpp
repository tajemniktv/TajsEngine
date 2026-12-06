#include "engine/scene/project_authoring.h"
#include "engine/scene/components.h"

#include <algorithm>
#include <cwchar>
#include <format>
#include <limits>
#include <stdexcept>
#include <utility>

namespace tajs::scene
    {
    namespace
        {
        bool same_asset(const assets::AssetRecord & left, const assets::AssetRecord & right)
            {
            return left . name == right . name && left . folder == right . folder && left . source == right . source &&
                   left . source_key == right . source_key && left . import_provenance == right . import_provenance && left .
                   shares_payload(right);
            }

        bool same_path(const std::filesystem::path & left, const std::filesystem::path & right)
            {
            return _wcsicmp(left . c_str(), right . c_str()) == 0;
            }

        std::string path_text(const std::filesystem::path & path)
            {
            const auto text = path . generic_u8string();
            return {text . begin(), text . end()};
            }

        std::uint64_t next_revision(std::uint64_t revision)
            {
            if (revision == std::numeric_limits <std::uint64_t>::max())
                {
                throw std::overflow_error("Saved revision exhausted.");
                }
            return revision + 1U;
            }
        } // namespace

    std::vector <ProjectReference> find_project_references(
            const NativeProject *               project,
            assets::AssetId                     target,
            const assets::AssetDatabase *       draft_assets,
            const LevelDocument *               draft_level,
            const std::filesystem::path &       draft_level_path,
            std::span <const ProjectLevelDraft> other_drafts
            )
        {
        std::vector <ProjectReference> result;
        if (!target)
            return result;
        const auto index = [&]
            {
            const auto * store = project != nullptr ? &project -> asset_store() : nullptr;
            if (draft_assets)
                {
                for (const auto owner : draft_assets -> references_to(target))
                    {
                    const auto & record = *draft_assets -> find(owner);
                    const auto * saved  = store != nullptr ? store -> find(owner) : nullptr;
                    result . push_back(
                                       {
                                       ProjectReferenceKind::Asset,
                                       owner,
                                       record . name,
                                       saved != nullptr ? saved -> path : std::filesystem::path{}
                                       }
                                      );
                    }
                }
            else if (store)
                {
                for (const auto owner : store -> references_to(target))
                    {
                    const auto & entry = *store -> find(owner);
                    result . push_back({ProjectReferenceKind::Asset, owner, entry . metadata . name, entry . path});
                    }
                }
            assets::AssetId draft_level_id{};
            if (project)
                {
                for (const auto & level : project -> levels())
                    {
                    if (draft_level && same_path(draft_level_path, level . path))
                        {
                        draft_level_id = level . metadata . id;
                        continue;
                        }
                    if (std::ranges::any_of(other_drafts, [&](const auto & draft) { return same_path(draft . path, level . path); }))
                        {
                        continue;
                        }
                    if (std::ranges::contains(level . metadata . dependencies, target))
                        {
                        result . push_back({ProjectReferenceKind::Level, level . metadata . id, level . metadata . name, level . path});
                        }
                    }
                }
            for (const auto & draft : other_drafts)
                {
                if (std::ranges::contains(scene_asset_references(*draft . document), target))
                    {
                    result . push_back({ProjectReferenceKind::Level, draft . id, draft . name, draft . path});
                    }
                }
            if (draft_level)
                {
                for (const auto & entity : draft_level -> objects)
                    {
                    if (std::ranges::contains(entity_asset_references(entity), target))
                        {
                        result . push_back({ProjectReferenceKind::Level, draft_level_id, entity . name, draft_level_path, entity . id});
                        }
                    }
                }
            };
        if (project)
            project -> asset_store() . with_read_lock(index);
        else
            index();
        return result;
        }

    ProjectAssetRevisions project_asset_revisions(const NativeProject & project)
        {
        const auto            entries = project . asset_store() . entries();
        ProjectAssetRevisions revisions;
        revisions . reserve(entries . size());
        for (const auto & entry : entries)
            revisions . emplace(entry . metadata . id, entry . metadata . revision);
        return revisions;
        }

    NativeLevelSnapshot PreparedLevelSave::take_snapshot()
        {
        return {std::move(level), std::move(write . path), std::move(write . contents)};
        }

    PreparedLevelSave prepare_level_save(
            const NativeProject &         project,
            const std::filesystem::path & destination,
            LevelDocument                 document,
            const NativeLevelSnapshot *   opened
            )
        {
        const auto   path     = std::filesystem::weakly_canonical(std::filesystem::absolute(destination));
        const auto * expected = opened && opened -> path == path ? opened : nullptr;
        const auto   stem     = path . stem() . u8string();
        NativeLevel  level{
                expected != nullptr ? expected -> level . id : assets::new_asset_id(),
                expected != nullptr ? expected -> level . name : std::string(stem . begin(), stem . end()),
                expected != nullptr ? next_revision(expected -> level . revision) : 1U,
                std::move(document)
                };
        auto write = project . level_write(path, level, expected);
        return {std::move(level), std::move(write)};
        }

    NativeLevelSnapshot save_project_level(
            NativeProject &                               project,
            const std::filesystem::path &                 destination,
            LevelDocument                                 document,
            const NativeLevelSnapshot *                   opened,
            const assets::AssetDatabase &                 before,
            const assets::AssetDatabase &                 draft,
            ProjectAssetRevisions &                       revisions,
            std::span <const assets::NativeDocumentWrite> extra_documents
            )
        {
        auto prepared = prepare_level_save(project, destination, std::move(document), opened);
        if (extra_documents . empty())
            {
            write_project_changes(project, before, draft, revisions, std::span(&prepared . write, 1U));
            }
        else
            {
            std::vector <assets::NativeDocumentWrite> documents(extra_documents . begin(), extra_documents . end());
            documents . push_back(prepared . write);
            write_project_changes(project, before, draft, revisions, documents);
            }
        return prepared . take_snapshot();
        }

    void write_project_changes(
            NativeProject &                               project,
            const assets::AssetDatabase &                 before,
            const assets::AssetDatabase &                 draft,
            ProjectAssetRevisions &                       revisions,
            std::span <const assets::NativeDocumentWrite> documents
            )
        {
        auto &                                  store = project . asset_store();
        std::vector <assets::NativeAssetWrite>  writes;
        std::vector <assets::NativeAssetDelete> deletions;
        if (&before != &draft)
            {
            for (const auto & asset : draft . records())
                {
                const auto * saved = before . find(asset . id);
                if (saved && same_asset(asset, *saved))
                    continue;

                auto       record   = asset;
                const auto expected = saved != nullptr ? std::optional(revisions . at(asset . id)) : std::nullopt;
                if (const auto prior = revisions . find(asset . id); prior != revisions . end())
                    {
                    record . revision = std::max(record . revision, next_revision(prior -> second));
                    }
                std::filesystem::path path;
                if (saved && (saved -> name != record . name || saved -> folder != record . folder))
                    {
                    path = store . edited_path(record . id, record . name, record . folder);
                    }
                writes . push_back({std::move(record), expected, std::move(path)});
                }
            for (const auto & asset : before . records())
                {
                if (draft . find(asset . id) == nullptr)
                    deletions . push_back({asset . id, revisions . at(asset . id)});
                }
            }

        std::optional <ProjectAssetRevisions> published_revisions;
        if (!writes . empty())
            {
            published_revisions = revisions;
            for (const auto & write : writes)
                {
                published_revisions -> insert_or_assign(write . record . id, write . record . revision);
                }
            }
        std::optional <std::vector <NativeLevelEntry>> saved_levels;
        const auto                                     levels_outside_batch = [&]() -> const std::vector <NativeLevelEntry> &
            {
            if (!saved_levels)
                {
                std::vector <std::filesystem::path> staged_paths;
                for (const auto & document : documents)
                    {
                    staged_paths . push_back(std::filesystem::weakly_canonical(project . path() . parent_path() / document . path));
                    }
                saved_levels = project . levels();
                std::erase_if(
                              *saved_levels,
                              [&](const NativeLevelEntry & entry)
                                  {
                                  return std::ranges::any_of(
                                                             staged_paths,
                                                             [&](const std::filesystem::path & path)
                                                                 {
                                                                 return same_path(path, entry . path);
                                                                 }
                                                            );
                                  }
                             );
                }
            return *saved_levels;
            };
        const auto check_external_references = [&](assets::AssetId id)
            {
            for (const auto & entry : levels_outside_batch())
                {
                if (std::ranges::contains(entry . metadata . dependencies, id))
                    {
                    throw std::runtime_error("An authored level refers to this asset: " + path_text(entry . path));
                    }
                }
            };
        const auto check_external_slots = [&](assets::AssetId mesh, std::string_view slot)
            {
            for (const auto & entry : levels_outside_batch())
                {
                for (const auto & reference : entry . metadata . mesh_slots)
                    {
                    if (reference . mesh == mesh && reference . slot == slot)
                        {
                        throw std::invalid_argument(
                                                    std::format(
                                                                "Material slot '{}' on mesh {} is missing for entity {} in {}.",
                                                                slot,
                                                                assets::asset_id_string(mesh),
                                                                reference . entity,
                                                                path_text(entry . path)
                                                               )
                                                   );
                        }
                    }
                }
            };
        store . write(writes, documents, deletions, check_external_references, check_external_slots);
        if (published_revisions)
            revisions . swap(*published_revisions);
        }
    } // namespace tajs::scene
