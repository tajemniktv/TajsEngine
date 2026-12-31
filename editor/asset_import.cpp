#include "engine/core/tasks.h"
#include "engine/core/diagnostics/diagnostics.h"

#include "editor/asset_import.h"
#include "editor/scene_tools.h"
#include "editor/asset_preview_source.h"
#include "engine/scene/authoring.h"
#include "engine/core/log.h"

#include <format>
#include <map>
#include <stdexcept>
#include <utility>
#include <unordered_set>

namespace tajs::editor {
bool NormalComparisonJob::begin(std::unique_ptr<NormalComparisonJob>& slot, std::uint64_t generation, std::uint64_t view,
                                assets::AssetRecord const& record, scene::AssetEdit const& edit) {
    using enum scene::AssetOperation;
    bool const choose = edit.operation == SetTextureCompression && edit.property != "texture.normal_limit" && edit.value == "normal_error";
    if (!choose && edit.operation != SetTextureLimit && edit.operation != SetTextureMipmaps && edit.operation != SetTextureColorSpace)
        return false;
    auto const* texture = record.get<assets::Texture2DAsset>();
    if (!texture || (!choose && !texture->normal_selection))
        return false;
    if (slot)
        throw std::invalid_argument("A normal comparison is still running.");
    slot.reset(new NormalComparisonJob(generation, view, record, edit));
    return true;
}

NormalComparisonJob::NormalComparisonJob(std::uint64_t project, std::uint64_t owner, assets::AssetRecord const& record,
                                         scene::AssetEdit const& edit)
    : generation(project), view(owner), asset(record.id), original_(record) {
    result_ = core::async(core::Priority::Background, [request = request_, texture = *original_.get<assets::Texture2DAsset>(), edit] {
        return request.run([&](std::stop_token) { return scene::edited_texture(texture, edit); });
    });
}

NormalComparisonJob::~NormalComparisonJob() { request_.cancel(); }

void NormalComparisonJob::observe(std::uint64_t project, assets::AssetDatabase const* current) {
    auto const* record = current && project == generation ? current->find(asset) : nullptr;
    if (!record || !record->shares_payload(original_))
        request_.cancel();
}

bool NormalComparisonJob::ready(std::uint64_t project, assets::AssetDatabase const* current) {
    observe(project, current);
    return result_.wait_for(std::chrono::seconds::zero()) == std::future_status::ready;
}

std::optional<assets::Texture2DAsset> NormalComparisonJob::take(std::uint64_t project, assets::AssetDatabase const* current) {
    if (!ready(project, current))
        throw std::logic_error("Normal comparison is still running.");
    core::BackgroundTiming timing;
    return result_.get().take(timing);
}

namespace {
std::optional<std::filesystem::path> catalog_destination(scene::NativeProject const* project, ImportRequest const& request) {
    if (request.existing || request.destination.empty()) {
        return std::nullopt;
    }
    if (!project) {
        throw std::invalid_argument("Open a project to import into a content folder.");
    }
    return project->asset_store().asset_folder(request.destination);
}

} // namespace

void ImportRequest::select_sources(std::vector<std::filesystem::path> paths) {
    if (paths.empty()) {
        return;
    }
    source = std::move(paths.front());
    paths.erase(paths.begin());
    additional_sources = std::move(paths);
    if (!existing) {
        kind.reset();
    }
}

void ImportDraft::validate_review(assets::AssetDatabase const& current) const {
    for (auto id : reviewed) {
        auto const* old = baseline->find(id);
        auto const* now = current.find(id);
        if ((!old && now) || (old && (!now || old->revision != now->revision || !old->shares_payload(*now) || old->name != now->name ||
                                      old->folder != now->folder || old->source != now->source || old->source_key != now->source_key ||
                                      old->import_provenance != now->import_provenance))) {
            throw std::runtime_error("A reviewed asset changed. Inspect the source again.");
        }
    }
}

void ImportDraft::resolve_hierarchy(bool replace) {
    if (replace) {
        assets::replace_imported_hierarchy(catalog, std::move(imported.replace_hierarchy.value()));
    }
    imported.diagnostics.insert(imported.diagnostics.begin(),
                                replace ? "Replaced the imported composition hierarchy." : "Preserved the existing composition hierarchy.");
}

std::optional<std::filesystem::path> AssetImport::begin(scene::ProjectAuthoringSession const& session, std::uint64_t generation,
                                                        ImportRequest const& request) {
    TAJS_PROFILE_SCOPE_CATEGORY("Import transaction begin", diagnostics::Category::Asset);
    if (request.source.empty() || pending()) {
        return std::nullopt;
    }
    auto                        path = std::filesystem::absolute(request.source);
    auto const*                 project = session.project();
    auto                        destination_folder = catalog_destination(project, request);
    assets::NativeImportOptions options{
        .project_root = project ? project->path().parent_path() : std::filesystem::path{},
        .existing = request.existing,
        .mode = assets::ImportSourceMode::TrackOriginal,
        .refresh = static_cast<bool>(request.existing),
        .relink = request.relink,
        .allow_missing_textures = assets::is_model_source(path) ? request.allow_missing_textures : std::nullopt,
        .destination_folder = std::move(destination_folder),
        .mesh_import_collision = project ? project->descriptor().mesh_import_collision : assets::SharedCollision::Bounds,
    };
    auto const kind = request.kind.value_or(assets::native_import_source_kind(path).value_or(assets::AssetKind::StaticMesh));
    start(session, {.source = path,
                    .kind = kind,
                    .options = std::move(options),
                    .generation = generation,
                    .placement = request.place && assets::is_model_source(path) ? request.placement : std::nullopt});
    retry_.reset();
    return path;
}

void AssetImport::start(scene::ProjectAuthoringSession const& session, Context context) {
    auto baseline = session.database();
    stop_ = std::stop_source{};
    auto result = core::async(core::Priority::Interactive, [context, baseline, stop = stop_.get_token()] {
        TAJS_PROFILE_SCOPE_CATEGORY("Import read", diagnostics::Category::Asset);
        // Metadata-only lookups. Do not query shared ECS payloads on readers.
        if (stop.stop_requested())
            return assets::NativeImportSource{};
        auto source = assets::read_project_import(*baseline, context.source, context.kind, context.options);
        // An in-flight decoder can finish after project replacement. Release
        // its decoded buffers here instead of retaining them in the future.
        if (stop.stop_requested())
            return assets::NativeImportSource{};
        return source;
    });
    request_.emplace(Request{std::move(context), std::move(baseline), std::move(result)});
}

void AssetImport::retire(RetiredReads& retired) {
    retry_.reset();
    if (!request_)
        return;
    stop_.request_stop();
    retired.push_back(std::move(request_->result));
    request_.reset();
}

bool AssetImport::ready() const { return request_ && request_->result.wait_for(std::chrono::seconds(0)) == std::future_status::ready; }

namespace {
void failed_review(ImportDraft& draft, std::exception const& error) {
    draft.catalog = *draft.baseline;
    draft.affected.clear();
    draft.reviewed.clear();
    draft.proposal->result = {};
    auto& review = draft.proposal->review;
    review = {};
    review.summary = "Cannot prepare this source";
    bool const              missing = dynamic_cast<assets::MissingTextureDependency const*>(&error) != nullptr;
    assets::ImportReviewRow row{"dependency", missing ? "Missing external image" : "Invalid source", error.what(), {}, {}, true};
    if (missing) {
        row.choices.push_back({"recover", "Inspect without missing images"});
    }
    review.rows.push_back(std::move(row));
}

void inspect(ImportDraft& draft) {
    auto& proposal = *draft.proposal;
    draft.catalog = *draft.baseline;
    draft.affected.clear();
    draft.reviewed.clear();
    draft.defer_save = false;
    try {
        if (draft.reload) {
            draft.reload = false;
            proposal.decisions.clear();
            proposal.source = assets::read_project_import(draft.catalog, draft.source, draft.kind, proposal.options);
        }
        assets::prepare_native_import(draft.catalog, proposal);
        // Keep the read set as well as the write set. Borrowed definitions
        // and retained assignments can affect validation without being edited.
        if (auto const* owner = draft.catalog.find(proposal.result.asset); owner && owner->import_provenance) {
            for (auto const& asset : draft.catalog.records()) {
                if (asset.import_provenance && asset.import_provenance->group == owner->import_provenance->group) {
                    draft.reviewed.push_back(asset.id);
                }
            }
            // Some chosen references are masked by a local override in the
            // merged graph. They still form part of the reviewed source baseline.
            for (auto const& row : proposal.review.rows) {
                if (row.targets && !row.selected.empty() &&
                    std::ranges::contains(*row.targets, row.selected, &assets::ImportChoice::value)) {
                    draft.reviewed.push_back(assets::parse_asset_id(row.selected));
                }
            }
            std::unordered_set<assets::AssetId, assets::AssetIdHash> seen(draft.reviewed.begin(), draft.reviewed.end());
            for (std::size_t i = 0; i < draft.reviewed.size(); ++i) {
                if (auto const* record = draft.catalog.find(draft.reviewed[i])) {
                    for (auto id : record->dependencies()) {
                        if (seen.insert(id).second) {
                            draft.reviewed.push_back(id);
                        }
                    }
                }
            }
            if (proposal.result.replace_hierarchy) {
                draft.reviewed.append_range(draft.baseline->references_to(owner->id));
            }
            if (draft.placement) {
                draft.reviewed.push_back(draft.placement->level);
            }
        }
        std::string                             saving;
        std::map<std::string_view, std::size_t> kinds;
        std::size_t                             created = 0;
        for (auto id : draft.catalog.change_candidates(*draft.baseline)) {
            auto const* after = draft.catalog.find(id);
            auto const* before = draft.baseline->find(id);
            if (!after || (before && before->revision == after->revision && before->shares_payload(*after) &&
                           before->import_provenance == after->import_provenance)) {
                continue;
            }
            draft.affected.push_back(
                {after->kind() == assets::AssetKind::Scene ? scene::DocumentKind::Scene : scene::DocumentKind::Asset, id});
            ++kinds[assets::asset_kind_name(after->kind())];
            created += !before;
            saving += "\n" + after->name;
        }
        if (draft.refreshing && proposal.result.asset) {
            std::string summary = std::format("Update {}   ·   Create {}\n", draft.affected.size() - created, created);
            for (auto const& [name, count] : kinds)
                summary += std::format("\n{} · {}", name, count);
            summary +=
                "\n\nLocal edits are kept unless you choose to use the file instead. Select an asset to review its settings. See Save group for the full list.";
            summary += "\n\nChoose Apply changes to update the project, or Cancel to leave it unchanged.";
            proposal.review.rows.insert(proposal.review.rows.begin(),
                                        assets::ImportReviewRow{"overview", "Reimport summary", std::move(summary)});
            if (!proposal.review.blocked() && proposal.focus.empty())
                proposal.focus = "overview";
        }
        proposal.review.rows.push_back(
            {"save", "Save group", "Changed assets" + saving + (draft.placement ? "\nPlacement remains unsaved." : "")});
    } catch (std::exception const& error) {
        failed_review(draft, error);
    }
}
} // namespace

std::optional<ImportDraft> AssetImport::take(scene::ProjectAuthoringSession const& session, std::uint64_t generation) {
    TAJS_PROFILE_SCOPE_CATEGORY("Import apply", diagnostics::Category::Asset);
    if (!ready()) {
        return std::nullopt;
    }
    auto request = std::move(request_.value());
    request_.reset();
    if (request.context.generation != generation) {
        return std::nullopt;
    }
    try {
        auto        catalog = *session.database();
        auto const& options = request.context.options;
        auto const  reviewing = !options.project_root.empty() && assets::reviewable_import(request.context.source);
        auto        draft =
            ImportDraft{catalog, {}, request.context.source, options.refresh, request.context.placement, session.database(), generation};
        if (reviewing) {
            draft.kind = request.context.kind;
            draft.proposal = std::make_shared<assets::NativeImportProposal>();
            draft.proposal->options = options;
        }
        assets::NativeImportSource source;
        try {
            source = request.result.get();
        } catch (std::exception const& error) {
            if (!reviewing) {
                throw;
            }
            failed_review(draft, error);
            return draft;
        }
        // Rebase additions on the latest pages. A relink or a change to
        // source policy invalidates prepared bytes, even in the same project.
        if (request.baseline != session.database()) {
            auto const& before = *request.baseline;
            auto const* old = before.find(options.existing);
            auto const* target = catalog.find(options.existing);
            if ((options.existing && (!old || !target || target->revision != old->revision || target->source != old->source ||
                                      target->import_provenance != old->import_provenance || !target->shares_payload(*old))) ||
                assets::native_import_model_options(before, source.path, options) !=
                    assets::native_import_model_options(catalog, source.path, options))
                throw std::runtime_error("Import target or source options changed. Retry the import.");
        }
        if (reviewing) {
            draft.proposal->source = std::move(source);
            inspect(draft);
            return draft;
        }
        auto result = assets::apply_native_import(catalog, std::move(source), options);
        if (request.context.options.existing && !request.context.placement) {
            result.asset = request.context.options.existing;
        }
        return ImportDraft{std::move(catalog),
                           std::move(result),
                           std::move(request.context.source),
                           request.context.options.refresh,
                           request.context.placement,
                           session.database(),
                           generation};
    } catch (assets::MissingTextureDependency const&) {
        if (!assets::native_import_model_options(*request.baseline, request.context.source, request.context.options)
                 .allow_missing_textures) {
            retry_ = std::move(request.context);
        }
        throw;
    }
}

std::optional<std::filesystem::path> AssetImport::retry_without_missing_textures(scene::ProjectAuthoringSession const& session,
                                                                                 std::uint64_t const                   generation) {
    if (pending() || !retry_) {
        return std::nullopt;
    }
    if (retry_->generation != generation) {
        retry_.reset();
        return std::nullopt;
    }
    auto context = *retry_;
    context.options.allow_missing_textures = true;
    auto const path = context.source;
    start(session, std::move(context));
    retry_.reset();
    return path;
}

using scene::DocumentKey;

static ImportPublication commit_import(scene::ProjectAuthoringSession& session, ImportDraft& draft) {
    TAJS_PROFILE_SCOPE_CATEGORY("Import commit", diagnostics::Category::Asset);
    scene::SessionEdit publication;
    scene::EntityId    placed = 0;
    if (draft.placement) {
        auto const& placement = *draft.placement;
        auto const* target = session.find_scene(placement.level);
        if (target && target->document && draft.imported.asset != placement.level) {
            publication.scene = placement.level;
            publication.document = *target->document;
            auto const preview = std::get<scene::RenderWorldSnapshot>(build_asset_preview(draft.catalog, draft.imported.asset, 0, false));
            placed = scene::place_asset(*publication.document, draft.catalog, draft.imported.asset,
                                        placement_translation(preview.bounds, placement.position, placement.surface));
        } else {
            draft.imported.diagnostics.push_back("Could not place the linked instance in the requested Scene.");
        }
    }
    auto const verb = draft.refreshing ? "Reimport" : placed ? "Import and place" : "Import";
    publication.label = std::format("{} · {}", verb, project::native_files::path_text(draft.source.filename()));
    publication.database = std::make_shared<assets::AssetDatabase const>(std::move(draft.catalog));
    return ImportPublication{session.commit(std::move(publication)), placed, {}};
}

static void collect_import(ImportPublication const& publication, ImportDraft const& draft, std::vector<DocumentKey>& save) {
    // Placement may modify an already dirty Scene. Never save it as a side effect.
    for (auto key : publication.edited.documents)
        if (!publication.placed || key.id != draft.placement->level)
            save.push_back(key);
    for (auto const& note : draft.imported.diagnostics)
        core::log(core::LogLevel::Warning, "assets", note);
}

ImportPublication write_import(scene::ProjectAuthoringSession& session, std::uint64_t generation, AssetImport& reader,
                               std::span<BatchRead> batch, std::shared_ptr<ImportDraft> resolved, bool replace,
                               std::atomic_size_t& progress) {
    if (resolved && resolved->generation != generation)
        throw std::runtime_error("The project changed during review. Inspect the source again.");
    if (resolved && resolved->baseline != session.database()) {
        if (!resolved->proposal) {
            throw std::runtime_error("The project changed during review. Inspect the source again.");
        }
        resolved->validate_review(*session.database());
        if (resolved->approved) {
            std::vector<assets::AssetRecord> edits;
            for (auto key : resolved->affected) {
                edits.push_back(*resolved->catalog.find(key.id));
            }
            resolved->catalog = session.database()->with_changes(edits);
        }
        resolved->baseline = session.database();
    }
    if (!batch.empty()) {
        ImportPublication        combined{};
        std::vector<DocumentKey> save;
        for (std::size_t i = 0; i < batch.size(); ++i) {
            progress.store(i, std::memory_order_relaxed);
            auto& slot = batch[i];
            if (!slot.error.empty())
                continue;
            try {
                auto draft = slot.reader.take(session, generation);
                if (!draft)
                    throw std::runtime_error("Import request expired.");
                if (draft->proposal) {
                    auto& proposal = *draft->proposal;
                    if (proposal.review.blocked()) {
                        auto const issue = std::ranges::find(proposal.review.rows, true, &assets::ImportReviewRow::blocking);
                        throw std::runtime_error(issue->title + ": " + issue->detail);
                    }
                    // Batch acceptance is creation only, including when a new root
                    // would reuse or refresh existing members of a source group.
                    if (draft->baseline->find(proposal.result.asset) ||
                        std::ranges::any_of(draft->affected, [&](auto key) { return draft->baseline->find(key.id) != nullptr; })) {
                        throw std::runtime_error("Import this source separately to review changes.");
                    }
                    assets::accept_native_import(draft->catalog, proposal);
                    draft->imported = std::move(proposal.result);
                }
                auto item = commit_import(session, *draft);
                collect_import(item, *draft, save);
                auto& change = combined.edited;
                change.catalog_changed |= item.edited.catalog_changed;
                change.documents.append_range(item.edited.documents);
                change.render_inputs.append_range(item.edited.render_inputs);
                combined.selected = draft->imported.asset;
                if (item.placed) {
                    combined.placed = item.placed;
                    combined.placement = draft->placement;
                }
            } catch (std::exception const& error) {
                slot.error = wide(error.what());
            }
        }
        progress.store(batch.size(), std::memory_order_relaxed);
        combined.save = std::move(save);
        return combined;
    }
    auto draft = resolved ? std::optional<ImportDraft>(std::move(*resolved)) : reader.take(session, generation);
    if (!draft)
        return {};
    if (draft->proposal) {
        if (!draft->approved) {
            if (resolved) {
                inspect(*draft);
            }
            return {.draft = std::move(draft), .needs_choice = true};
        }
        assets::accept_native_import(draft->catalog, *draft->proposal);
        draft->imported = std::move(draft->proposal->result);
        if (draft->proposal->options.existing && !draft->placement) {
            draft->imported.asset = draft->proposal->options.existing;
        }
    } else if (resolved)
        draft->resolve_hierarchy(replace);
    else if (draft->imported.replace_hierarchy)
        return {.draft = std::move(draft), .needs_choice = true};
    auto                     result = commit_import(session, *draft);
    std::vector<DocumentKey> save;
    collect_import(result, *draft, save);
    progress.store(1, std::memory_order_relaxed);
    if (!draft->defer_save) {
        result.save = std::move(save);
    }
    result.selected = draft->imported.asset;
    result.placement = draft->placement;
    result.draft = std::move(draft);
    return result;
}
} // namespace tajs::editor
