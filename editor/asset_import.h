#pragma once

#include "engine/assets/native_import.h"
#include "engine/core/background_request.h"
#include "engine/project/project_authoring_session.h"

#include <atomic>
#include <future>
#include <stop_token>
#include <optional>
#include <vector>

namespace tajs::scene {
struct AssetEdit;
}

namespace tajs::editor {
// Bound the number of large product comparisons. A worker only holds the
// input texture. The editor publishes into the current catalog after validation.
class NormalComparisonJob {
public:
    static bool begin(std::unique_ptr<NormalComparisonJob>& slot, std::uint64_t generation, std::uint64_t view,
                      assets::AssetRecord const& record, scene::AssetEdit const& edit);
    ~NormalComparisonJob();
    void observe(std::uint64_t generation, assets::AssetDatabase const* current);
    [[nodiscard]] bool ready(std::uint64_t generation, assets::AssetDatabase const* current);
    [[nodiscard]] std::optional<assets::Texture2DAsset> take(std::uint64_t generation, assets::AssetDatabase const* current);
    std::uint64_t const   generation, view;
    assets::AssetId const asset;

private:
    NormalComparisonJob(std::uint64_t generation, std::uint64_t view, assets::AssetRecord const& record, scene::AssetEdit const& edit);
    assets::AssetRecord                                             original_;
    core::BackgroundRequest                                         request_{sizeof(assets::Texture2DAsset)};
    std::future<core::BackgroundCompletion<assets::Texture2DAsset>> result_;
};

struct ImportPlacement {
    assets::AssetId   level;
    DirectX::XMFLOAT3 position;
    bool              surface = false;
};

struct ImportRequest {
    std::filesystem::path              source{}, destination{};
    std::vector<std::filesystem::path> additional_sources{};
    assets::AssetId                    existing{};
    std::optional<assets::AssetKind>   kind{};
    std::optional<bool>                allow_missing_textures{};
    std::optional<ImportPlacement>     placement{};
    bool                               relink = false;
    bool                               place = false;

    void select_sources(std::vector<std::filesystem::path> paths);
};

struct ImportDraft {
    assets::AssetDatabase          catalog;
    assets::NativeImportResult     imported;
    std::filesystem::path          source;
    bool                           refreshing;
    std::optional<ImportPlacement> placement;

    std::shared_ptr<assets::AssetDatabase const>  baseline{};
    std::uint64_t                                 generation{};
    std::shared_ptr<assets::NativeImportProposal> proposal{};
    assets::AssetKind                             kind = assets::AssetKind::Scene;
    bool                                          approved = false;
    bool                                          reload = false;
    bool                                          defer_save = false;
    std::vector<scene::DocumentKey>               affected{};
    std::vector<assets::AssetId>                  reviewed{};
    void validate_review(assets::AssetDatabase const& current) const;
    void resolve_hierarchy(bool replace);
};

// Owns source reads and import staging. Only the exclusive session owner
// may consume a result and commit it to the requesting generation.
class AssetImport {
public:
    std::optional<std::filesystem::path> begin(scene::ProjectAuthoringSession const& session, std::uint64_t generation,
                                               ImportRequest const& request);
    [[nodiscard]] bool pending() const { return request_.has_value(); }
    [[nodiscard]] bool ready() const;
    [[nodiscard]] std::optional<ImportDraft> take(scene::ProjectAuthoringSession const& session, std::uint64_t generation);
    [[nodiscard]] bool missing_texture_retry_available() const { return retry_.has_value(); }
    [[nodiscard]] std::optional<std::filesystem::path> retry_without_missing_textures(scene::ProjectAuthoringSession const& session,
                                                                                      std::uint64_t                         generation);
    void discard_ready() {
        if (ready()) {
            request_.reset();
        }
    }
    using RetiredReads = std::vector<std::future<assets::NativeImportSource>>;
    void retire(RetiredReads& retired);
    void discard_retry() { retry_.reset(); }

private:
    struct Context {
        std::filesystem::path          source;
        assets::AssetKind              kind;
        assets::NativeImportOptions    options;
        std::uint64_t                  generation;
        std::optional<ImportPlacement> placement;
    };
    struct Request {
        Context                                      context;
        std::shared_ptr<assets::AssetDatabase const> baseline;
        std::future<assets::NativeImportSource>      result;
    };
    void start(scene::ProjectAuthoringSession const& session, Context context);

    std::stop_source       stop_;
    std::optional<Request> request_;
    std::optional<Context> retry_;
};
struct BatchRead {
    std::filesystem::path path;
    AssetImport           reader;
    std::wstring          error;
};

struct ImportPublication {
    scene::SessionChange            edited{};
    scene::EntityId                 placed{};
    std::wstring                    save_error{};
    assets::AssetId                 selected{};
    std::optional<ImportPlacement>  placement{};
    std::optional<ImportDraft>      draft{};
    bool                            needs_choice = false;
    std::vector<scene::DocumentKey> save{};
};

// Run on a private staging session. The editor accepts its transactions before persistence.
ImportPublication write_import(scene::ProjectAuthoringSession& session, std::uint64_t generation, AssetImport& reader,
                               std::span<BatchRead> batch, std::shared_ptr<ImportDraft> resolved, bool replace,
                               std::atomic_size_t& progress);
} // namespace tajs::editor
