#pragma once

#include "engine/scene/document.h"

#include <deque>
#include <functional>
#include <memory>
#include <unordered_map>

namespace tajs::assets {
class AssetDatabase;
}

namespace tajs::scene {
struct ProjectRenderSettings;

// Optional host focus retained with a transaction. It has no effect on authored data.
struct AuthoringSelection {
    EntityId id = 0;
};

struct AuthoringSnapshot {
    LevelDocument                                document;
    AuthoringSelection                           selection{};
    std::uint64_t                                revision = 0;
    std::shared_ptr<assets::AssetDatabase const> database{};
    std::shared_ptr<ProjectRenderSettings const> project_settings{};
    assets::AssetId                              level{};
};

struct LevelDraft {
    LevelDocument      document;
    AuthoringSelection selection;
    std::uint64_t      revision = 0;
};

enum class HistoryDirection { Undo, Redo };

class AuthoringHistory {
public:
    using Prepare = std::function<void(AuthoringSnapshot const&)>;

    void reset(AuthoringSnapshot& current, AuthoringSnapshot initial);
    void visit(AuthoringSnapshot& current, AuthoringSnapshot next, Prepare const& prepare = {});
    [[nodiscard]] LevelDraft const* parked_level(assets::AssetId level) const;
    void forget_parked_level(assets::AssetId level);
    using AssetCatalog = std::shared_ptr<assets::AssetDatabase const>;
    // Stage replacement catalogs before a path-only publication, retaining shared snapshots.
    void remap_asset_catalogs(AuthoringSnapshot& current, AssetCatalog& saved,
                              std::function<AssetCatalog(AssetCatalog const&)> const& remap, std::function<void()> const& publish);
    void commit(AuthoringSnapshot& current, AuthoringSnapshot next, bool level_changed, Prepare const& prepare = {});
    // A host may publish many transient previews during one gesture. Record only its starting state.
    void commit_preview(AuthoringSnapshot& current, AuthoringSnapshot before);
    bool restore(AuthoringSnapshot& current, HistoryDirection direction, Prepare const& prepare = {});
    [[nodiscard]] bool can_undo() const { return !undo_.empty(); }
    [[nodiscard]] bool can_redo() const { return !redo_.empty(); }

private:
    struct Entry {
        AuthoringSnapshot  snapshot;
        AuthoringSelection return_selection;
    };

    std::uint64_t allocate_revision();
    void finish_commit();

    std::deque<Entry>                                                    undo_, redo_;
    std::unordered_map<assets::AssetId, LevelDraft, assets::AssetIdHash> parked_;
    std::uint64_t                                                        next_revision_ = 1;
};
} // namespace tajs::scene
