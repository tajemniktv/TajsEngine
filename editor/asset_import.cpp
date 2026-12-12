#include "engine/core/diagnostics/diagnostics.h"

#include "editor/asset_import.h"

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
    auto        path = std::filesystem::weakly_canonical(std::filesystem::absolute(request.source));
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
    auto const managed_source = assets::native_import_reads_managed_source(*session.database(), context.source, context.options);
    auto const model_options = assets::native_import_model_options(*session.database(), context.source, context.options);
    auto result = std::async(std::launch::async, assets::read_native_import, context.source, context.kind, managed_source, model_options);
    request_.emplace(Request{.context = std::move(context), .model_options = model_options, .result = std::move(result)});
}

bool AssetImport::ready() const { return request_ && request_->result.wait_for(std::chrono::seconds(0)) == std::future_status::ready; }

std::optional<ImportDraft> AssetImport::take(scene::ProjectAuthoringSession const& session, std::uint64_t generation) {
    TAJS_PROFILE_SCOPE_CATEGORY("Import transaction publication", diagnostics::Category::Asset);
    if (!ready()) {
        return std::nullopt;
    }
    auto request = std::move(request_.value());
    request_.reset();
    if (request.context.generation != generation) {
        return std::nullopt;
    }
    try {
        auto catalog = *session.database();
        auto result = assets::apply_native_import(catalog, request.result.get(), request.context.options);
        if (request.context.options.existing && !request.context.placement) {
            result.asset = request.context.options.existing;
        }
        return ImportDraft{std::move(catalog), std::move(result), std::move(request.context.source), request.context.options.refresh,
                           request.context.placement};
    } catch (assets::MissingTextureDependency const&) {
        if (!request.model_options.allow_missing_textures) {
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
} // namespace tajs::editor
