#pragma once

#include "engine/assets/native_import.h"
#include "engine/project/project_authoring_session.h"

#include <future>
#include <optional>

namespace tajs::editor {
struct ImportDraft {
    assets::AssetDatabase      catalog;
    assets::NativeImportResult imported;
    std::filesystem::path      source;
    bool                       refreshing;

    void resolve_hierarchy(bool replace);
};

// Owns the source read and import staging. Only the main authoring thread
// consumes a result and commits it to the session that requested it.
class AssetImport {
public:
    std::optional<std::filesystem::path> begin(scene::ProjectAuthoringSession const& session, std::uint64_t generation,
                                               std::filesystem::path const& source, assets::AssetKind kind, assets::AssetId existing,
                                               bool managed, bool relink, std::filesystem::path const& destination = {});
    [[nodiscard]] bool pending() const { return request_.has_value(); }
    [[nodiscard]] bool ready() const;
    [[nodiscard]] std::optional<ImportDraft> take(scene::ProjectAuthoringSession const& session, std::uint64_t generation);
    [[nodiscard]] bool missing_texture_retry_available() const { return retry_.has_value(); }
    [[nodiscard]] std::optional<std::filesystem::path> retry_without_missing_textures(scene::ProjectAuthoringSession const& session,
                                                                                      std::uint64_t                         generation);
    void discard_retry() { retry_.reset(); }

private:
    struct Context {
        std::filesystem::path       source;
        assets::AssetKind           kind;
        assets::NativeImportOptions options;
        std::uint64_t               generation;
    };
    struct Request {
        Context                                 context;
        assets::ModelImportOptions              model_options;
        std::future<assets::NativeImportSource> result;
    };
    void start(scene::ProjectAuthoringSession const& session, Context context);

    std::optional<Request> request_;
    std::optional<Context> retry_;
};
} // namespace tajs::editor
