#include "engine/core/tasks.h"
#include "engine/core/diagnostics/diagnostics.h"

#include "editor/asset_import.h"
#include "editor/scene_tools.h"
#include "editor/asset_preview_source.h"
#include "engine/scene/authoring.h"
#include "engine/core/log.h"

#include <stdexcept>
#include <utility>

namespace tajs::editor {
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

std::optional<std::filesystem::path> original_managed_source(assets::AssetDatabase const& database, ImportRequest const& request) {
    // Managed reimports can use the saved snapshot while the original is offline.
    // Switching to a reference explicitly requires the original source.
    if (!request.existing || request.relink || request.mode != assets::ImportSourceMode::Standalone) {
        return std::nullopt;
    }
    auto const* record = database.find(request.existing);
    if (record && record->import_provenance && record->import_provenance->mode == assets::ImportSourceMode::Managed) {
        return record->import_provenance->original_source;
    }
    return std::nullopt;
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
    auto        path = std::filesystem::absolute(request.source);
    auto const* project = session.project();
    auto        destination_folder = catalog_destination(project, request);
    path = original_managed_source(*session.database(), request).value_or(std::move(path));
    assets::NativeImportOptions options{
        .project_root = project ? project->path().parent_path() : std::filesystem::path{},
        .existing = request.existing,
        .mode = request.mode,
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
        auto const managed = assets::native_import_reads_managed_source(*baseline, context.source, context.options);
        auto const model = assets::native_import_model_options(*baseline, context.source, context.options);
        if (stop.stop_requested())
            return assets::NativeImportSource{};
        auto source = assets::read_native_import(context.source, context.kind, managed, model);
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
        auto        source = request.result.get();
        auto const& options = request.context.options;
        // Rebase additions on the latest pages. A relink or a change to
        // source policy invalidates prepared bytes, even in the same project.
        if (request.baseline != session.database()) {
            auto const& before = *request.baseline;
            auto const* old = before.find(options.existing);
            auto const* target = catalog.find(options.existing);
            if ((options.existing && (!old || !target || target->revision != old->revision || target->source != old->source ||
                                      target->import_provenance != old->import_provenance || !target->shares_payload(*old))) ||
                assets::native_import_reads_managed_source(before, source.path, options) !=
                    assets::native_import_reads_managed_source(catalog, source.path, options) ||
                assets::native_import_model_options(before, source.path, options) !=
                    assets::native_import_model_options(catalog, source.path, options))
                throw std::runtime_error("Import target or source options changed. Retry the import.");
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
    publication.database = std::make_shared<assets::AssetDatabase const>(std::move(draft.catalog));
    return ImportPublication{session.commit(std::move(publication)), placed, {}};
}

static std::wstring save_import(scene::ProjectAuthoringSession& session, std::vector<DocumentKey> const& documents) {
    if (session.project() && !documents.empty()) {
        try {
            TAJS_PROFILE_SCOPE_CATEGORY("Import save", diagnostics::Category::Asset);
            session.save(documents);
        } catch (std::exception const& error) {
            core::log_format(core::LogLevel::Warning, "editor", "Could not save imported assets: {}", error.what());
            return wide(error.what());
        }
    }
    return {};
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
    if (resolved && (resolved->generation != generation || resolved->baseline != session.database()))
        throw std::runtime_error("The project changed while choosing a hierarchy. Retry the reimport.");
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
        combined.save_error = save_import(session, save);
        return combined;
    }
    auto draft = resolved ? std::optional<ImportDraft>(std::move(*resolved)) : reader.take(session, generation);
    if (!draft)
        return {};
    if (resolved)
        draft->resolve_hierarchy(replace);
    else if (draft->imported.replace_hierarchy)
        return {.draft = std::move(draft), .needs_choice = true};
    auto                     result = commit_import(session, *draft);
    std::vector<DocumentKey> save;
    collect_import(result, *draft, save);
    progress.store(1, std::memory_order_relaxed);
    result.save_error = save_import(session, save);
    result.selected = draft->imported.asset;
    result.placement = draft->placement;
    result.draft = std::move(draft);
    return result;
}
} // namespace tajs::editor
