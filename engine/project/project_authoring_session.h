#pragma once

#include "engine/project/document_key.h"
#include "engine/project/project_authoring.h"

#include <deque>
#include <memory>
#include <utility>

namespace tajs::scene {
using AssetCatalog = std::shared_ptr<assets::AssetDatabase const>;
enum class HistoryDirection { Undo, Redo };

struct SessionLevel {
    assets::AssetId                      id;
    std::string                          name;
    std::filesystem::path                path;
    std::shared_ptr<LevelDocument const> document;
    std::optional<NativeLevelSnapshot>   saved;

private:
    friend class ProjectAuthoringSession;
    std::uint64_t version = 0;
    std::uint64_t saved_version = 0;
    EntityId      next_entity_id = 1;
};

struct SessionEdit {
    assets::AssetId                                        level{};
    std::optional<LevelDocument>                           document{};
    AssetCatalog                                           database{};
    std::optional<ProjectRenderSettings>                   settings{};
    std::vector<std::pair<assets::AssetId, LevelDocument>> additional_levels{};
    std::optional<DocumentKey>                             history_owner{};
};

struct SessionChange {
    std::vector<DocumentKey> documents;
    std::vector<DocumentKey> render_inputs;
};

// An authoring thread owns one session. Hosts select and present its documents independently.
class ProjectAuthoringSession {
public:
    using Levels = std::unordered_map<assets::AssetId, SessionLevel, assets::AssetIdHash>;

    void reset(std::unique_ptr<NativeProject> project = {}, AssetCatalog database = {});
    assets::AssetId publish_new_project(std::filesystem::path const& path, std::string name, assets::AssetId startup);
    [[nodiscard]] NativeProject* project() { return project_.get(); }
    [[nodiscard]] NativeProject const* project() const { return project_.get(); }
    [[nodiscard]] AssetCatalog const& database() const { return database_; }
    [[nodiscard]] ProjectRenderSettings const& settings() const { return *settings_; }
    [[nodiscard]] std::shared_ptr<ProjectRenderSettings const> const& settings_snapshot() const { return settings_; }
    [[nodiscard]] std::optional<DocumentKey> settings_document() const {
        return project_ ? std::optional<DocumentKey>{{DocumentKind::ProjectSettings, project_->descriptor().id}} : std::nullopt;
    }
    [[nodiscard]] bool settings_dirty() const { return *settings_ != saved_settings_; }
    [[nodiscard]] bool assets_dirty() const;
    [[nodiscard]] bool dirty(DocumentKey key) const;
    [[nodiscard]] bool dirty() const;
    [[nodiscard]] std::size_t unsaved_actions() const;

    [[nodiscard]] Levels const& levels() const { return levels_; }
    [[nodiscard]] SessionLevel const* find_level(assets::AssetId id) const;
    [[nodiscard]] bool is_scene(assets::AssetId id) const;
    assets::AssetId open_level(std::filesystem::path const& path);
    assets::AssetId open_level(NativeLevelSnapshot snapshot);
    assets::AssetId add_level(LevelDocument document, std::string name, std::filesystem::path path = {}, assets::AssetId id = {},
                              bool pristine = false);

    SessionChange commit(SessionEdit edit);
    // A scoped restore can skip unrelated transactions while preserving atomic actions.
    SessionChange restore(HistoryDirection direction, std::optional<DocumentKey> target = {});
    [[nodiscard]] bool can_restore(HistoryDirection direction, std::optional<DocumentKey> target = {}) const;
    SessionChange discard(DocumentKey key);
    // Reload changed saved documents as a single snapshot. A dirty session
    // keeps its drafts and reports a conflict instead of overwriting them.
    SessionChange refresh();
    [[nodiscard]] bool can_undo() const { return !undo_.empty(); }
    [[nodiscard]] bool can_redo() const { return !redo_.empty(); }

    SessionChange save(DocumentKey key, std::filesystem::path const& destination = {});
    SessionChange save(std::span<DocumentKey const> documents);
    SessionChange save_all();
    assets::AssetId save_level_as(assets::AssetId id, std::filesystem::path const& destination);
    assets::AssetId relocate_level(assets::AssetId id, std::filesystem::path const& destination, std::optional<std::string> name = {},
                                   bool duplicate = false);
    void set_startup_level(assets::AssetId id);
    void delete_level(assets::AssetId id, assets::AssetId replacement = {});
    void relocate_content_folder(std::filesystem::path const& source, std::filesystem::path const& destination);

private:
    using SettingsVersion = std::shared_ptr<ProjectRenderSettings const>;
    struct LevelVersion {
        std::shared_ptr<LevelDocument const> document;
        std::uint64_t                        version;
    };
    struct LevelChange {
        assets::AssetId id;
        LevelVersion    before, after;
    };
    struct AssetChange {
        assets::AssetId                    id;
        std::optional<assets::AssetRecord> before, after;
    };
    struct ActionChange {
        DocumentKey key;
        std::size_t before, after;
    };
    struct Transaction {
        std::vector<LevelChange>   levels;
        std::vector<AssetChange>   assets;
        SettingsVersion            settings_before, settings_after;
        std::vector<ActionChange>  actions;
        std::optional<DocumentKey> history_owner{};
        bool                       discard = false;
    };
    struct ActionRevision {
        std::uint64_t action;
        std::size_t   parent;
    };
    struct ActionCursor {
        std::size_t current = 0, saved = 0;
    };

    [[nodiscard]] SessionLevel& require_level(assets::AssetId id);
    [[nodiscard]] NativeProject& require_project();
    [[nodiscard]] NativeLevelSnapshot saved_level(assets::AssetId id);
    [[nodiscard]] bool asset_dirty(assets::AssetId id) const;
    [[nodiscard]] std::vector<assets::AssetId> dirty_assets() const;
    [[nodiscard]] std::uint64_t allocate_version();
    void validate_edit(Transaction const& transaction, std::span<LevelVersion const> versions, assets::AssetDatabase const& database) const;
    [[nodiscard]] AssetCatalog apply_assets(Transaction const& transaction, bool forward) const;
    SessionChange perform(Transaction transaction, AssetCatalog database);
    SessionChange apply(Transaction const& transaction, bool forward, AssetCatalog database);
    static std::deque<Transaction>::const_reverse_iterator find_restore(std::deque<Transaction> const& history,
                                                                        std::optional<DocumentKey>     target);
    SessionChange save_documents(std::span<DocumentKey const> requested, std::filesystem::path const& destination = {});
    void track_action(Transaction& transaction, DocumentKey key, std::uint64_t action);

    std::unique_ptr<NativeProject>                                         project_;
    AssetCatalog                                                           database_ = std::make_shared<assets::AssetDatabase const>();
    AssetCatalog                                                           saved_database_ = database_;
    SettingsVersion                                                        settings_ = std::make_shared<ProjectRenderSettings const>();
    ProjectRenderSettings                                                  saved_settings_;
    ProjectAssetRevisions                                                  asset_revisions_;
    std::unordered_map<assets::AssetId, EntityId, assets::AssetIdHash>     composition_entity_ids_;
    mutable std::unordered_map<assets::AssetId, bool, assets::AssetIdHash> asset_dirty_cache_;
    Levels                                                                 levels_;
    mutable Levels                                                         scene_views_;
    std::deque<Transaction>                                                undo_, redo_;
    std::array<std::unordered_map<assets::AssetId, ActionCursor, assets::AssetIdHash>, 3> action_cursors_;
    std::vector<ActionRevision>                                                           action_revisions_;
    mutable std::optional<std::size_t>                                                    unsaved_actions_;
    std::uint64_t                                                                         next_version_ = 1;
};
} // namespace tajs::scene
