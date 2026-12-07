#include "editor/asset_import.h"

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
                                                        assets::AssetId existing, bool managed, bool relink) {
    if (source.empty() || pending()) {
        return std::nullopt;
    }
    auto        path = std::filesystem::weakly_canonical(std::filesystem::absolute(source));
    auto const* record = session.database()->find(existing);
    bool const  managed_source =
        managed || (record && record->import_provenance && record->import_provenance->mode == assets::ImportSourceMode::Managed);
    auto const* project = session.project();
    request_.emplace(Request{.source = path,
                             .options =
                                 {
                                     .project_root = project ? project->path().parent_path() : std::filesystem::path{},
                                     .existing = existing,
                                     .mode = managed ? std::optional(assets::ImportSourceMode::Managed) : std::nullopt,
                                     .refresh = static_cast<bool>(existing),
                                     .relink = relink,
                                 },
                             .generation = generation,
                             .result = std::async(std::launch::async, assets::read_native_import, path, kind, managed_source)});
    return path;
}

bool AssetImport::ready() const { return request_ && request_->result.wait_for(std::chrono::seconds(0)) == std::future_status::ready; }

std::optional<ImportDraft> AssetImport::take(scene::ProjectAuthoringSession const& session, std::uint64_t generation) {
    if (!ready()) {
        return std::nullopt;
    }
    auto request = std::move(request_.value());
    request_.reset();
    if (request.generation != generation) {
        return std::nullopt;
    }
    auto catalog = *session.database();
    auto result = assets::apply_native_import(catalog, request.result.get(), request.options);
    if (request.options.existing) {
        result.asset = request.options.existing;
    }
    return ImportDraft{std::move(catalog), std::move(result), std::move(request.source), request.options.refresh};
}
} // namespace tajs::editor
