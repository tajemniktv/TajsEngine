#include "engine/core/diagnostics/diagnostics.h"

#include "editor/asset_import.h"

#include <stdexcept>
#include <utility>

namespace tajs::editor {
void ImportDraft::resolve_hierarchy(bool replace) {
    if (replace) {
        assets::replace_imported_hierarchy(catalog, std::move(imported.replace_hierarchy.value()));
    }
    imported.diagnostics.insert(imported.diagnostics.begin(),
                                replace ? "Replaced the imported composition hierarchy." : "Preserved the existing composition hierarchy.");
}

std::optional<std::filesystem::path> AssetImport::begin(scene::ProjectAuthoringSession const& session, std::uint64_t generation,
                                                        std::filesystem::path const& source, assets::AssetKind kind,
                                                        assets::AssetId existing, bool managed, bool relink,
                                                        std::filesystem::path const& destination) {
    TAJS_PROFILE_SCOPE_CATEGORY("Import transaction begin", diagnostics::Category::Asset);
    if (source.empty() || pending()) {
        return std::nullopt;
    }
    auto                                 path = std::filesystem::weakly_canonical(std::filesystem::absolute(source));
    auto const*                          project = session.project();
    std::optional<std::filesystem::path> destination_folder;
    if (!destination.empty()) {
        if (!project) {
            throw std::invalid_argument("Open a project to import into a content folder.");
        }
        destination_folder = project->asset_store().asset_folder(destination);
    }
    assets::NativeImportOptions options{
        .project_root = project ? project->path().parent_path() : std::filesystem::path{},
        .existing = existing,
        .mode = managed ? std::optional(assets::ImportSourceMode::Managed) : std::nullopt,
        .refresh = static_cast<bool>(existing),
        .relink = relink,
        .destination_folder = std::move(destination_folder),
    };
    start(session, {.source = path, .kind = kind, .options = std::move(options), .generation = generation});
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
        if (request.context.options.existing) {
            result.asset = request.context.options.existing;
        }
        return ImportDraft{std::move(catalog), std::move(result), std::move(request.context.source), request.context.options.refresh};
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
