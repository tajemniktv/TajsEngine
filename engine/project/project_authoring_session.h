#pragma once

#include "engine/platform/native_file_transaction.h"
#include "engine/project/document_key.h"
#include "engine/project/project_authoring.h"

#include <deque>
#include <memory>
#include <span>
#include <utility>

namespace tajs::scene {
using AssetCatalog = std::shared_ptr<assets::AssetDatabase const>;
enum class HistoryDirection { Undo, Redo };

struct HistoryPreview {
    std::uint64_t            action = 0;
    std::vector<std::string> documents;
    std::string              conflict;
    std::string              label;
    bool                     writes_project = false;
    std::string              detail{};
    std::size_t              document_count = 0;
};

struct SessionScene {
    assets::AssetId                      id;
    std::string                          name;
    std::filesystem::path                path;
    std::shared_ptr<SceneDocument const> document;
};

struct SessionEdit {
    assets::AssetId                                        scene{};
    std::optional<SceneDocument>                           document{};
    AssetCatalog                                           database{};
    std::optional<ProjectRenderSettings>                   settings{};
    std::vector<std::pair<assets::AssetId, SceneDocument>> additional_scenes{};
    // An inline asset editor also participates in its host's command routing.
    // It does not write or dirty the host document.
    std::optional<DocumentKey> inline_host{};
    std::string                label{};
};

struct ContentRelocation {
    std::filesystem::path source, destination;
};

struct SessionChange {
    std::vector<DocumentKey>         documents;
    std::vector<DocumentKey>         render_inputs;
    bool                             catalog_changed = false;
    std::optional<ContentRelocation> relocation;
};

// An authoring thread owns one session. Hosts select and present its documents independently.
class ProjectAuthoringSession {
    struct SavePoint {};
    struct StartupChoice {
        assets::AssetId              scene{};
        std::vector<assets::AssetId> deletions;
    };
    struct ActionCursor {
        std::size_t current = 0, saved = 0;
    };
    using ActionCursors = std::array<std::unordered_map<assets::AssetId, ActionCursor, assets::AssetIdHash>, 3>;
    using DetachParticipants = std::vector<std::pair<std::uint64_t, assets::AssetId>>;
    using SceneIds = std::unordered_map<assets::AssetId, EntityId, assets::AssetIdHash>;
    using SettingsVersion = std::shared_ptr<ProjectRenderSettings const>;

public:
    using SceneViews = std::unordered_map<assets::AssetId, SessionScene, assets::AssetIdHash>;

    void reset(std::unique_ptr<NativeProject> project = {}, AssetCatalog database = {});
    // Worker snapshots never own live views or history. Publish on the editor thread.
    [[nodiscard]] ProjectAuthoringSession stage_import() const;
    void accept_import(ProjectAuthoringSession staged);
    // Freeze authored inputs when the command arrives. The single writer
    // binds the durable baseline after accepting the preceding receipt.
    using SaveTicket = std::shared_ptr<SavePoint const>;
    class SaveDraft {
    public:
        [[nodiscard]] SaveTicket ticket() const { return successor; }

    private:
        friend class ProjectAuthoringSession;
        SaveTicket        predecessor, successor;
        AssetCatalog      database;
        SettingsVersion   settings;
        StartupChoice     startup;
        SceneIds          scene_ids;
        AssetDestinations destinations;
        ActionCursors     cursors;
    };
    [[nodiscard]] SaveDraft freeze_save(SaveTicket predecessor = {}) const;
    [[nodiscard]] ProjectAuthoringSession stage_save(SaveDraft draft) const;
    [[nodiscard]] ProjectAuthoringSession stage_save() const { return stage_save(freeze_save()); }
    void accept_save(ProjectAuthoringSession saved, SessionChange const& receipt);
    assets::AssetId publish_new_project(std::filesystem::path const& path, std::string name, assets::AssetId startup);
    [[nodiscard]] NativeProject* project() { return project_.get(); }
    [[nodiscard]] NativeProject const* project() const { return project_.get(); }
    [[nodiscard]] AssetCatalog const& database() const { return database_; }
    [[nodiscard]] ProjectRenderSettings const& settings() const { return *settings_; }
    [[nodiscard]] std::shared_ptr<ProjectRenderSettings const> const& settings_snapshot() const { return settings_; }
    [[nodiscard]] std::optional<DocumentKey> settings_document() const {
        return project_ ? std::optional<DocumentKey>{{DocumentKind::ProjectSettings, project_->descriptor().id}} : std::nullopt;
    }
    [[nodiscard]] assets::AssetId startup_scene() const { return startup_.scene; }
    [[nodiscard]] bool settings_dirty() const;
    [[nodiscard]] bool assets_dirty() const;
    [[nodiscard]] bool dirty(DocumentKey key) const;
    [[nodiscard]] bool dirty() const;
    [[nodiscard]] std::size_t unsaved_actions() const;

    [[nodiscard]] SessionScene const* find_scene(assets::AssetId id) const;
    [[nodiscard]] bool is_scene(assets::AssetId id) const;
    assets::AssetId open_scene(std::filesystem::path const& path);
    assets::AssetId add_scene(SceneDocument document, std::string name, std::filesystem::path path = {}, assets::AssetId id = {},
                              bool pristine = false);

    SessionChange commit(SessionEdit edit);
    SessionChange detach_scene(assets::AssetId scene, EntityId instance);
    // A scoped restore can skip unrelated transactions while preserving atomic actions.
    SessionChange restore(HistoryDirection direction, std::optional<DocumentKey> target = {});
    [[nodiscard]] bool can_restore(HistoryDirection direction, std::optional<DocumentKey> target = {}) const;
    [[nodiscard]] HistoryPreview preview_restore(HistoryDirection direction, std::optional<DocumentKey> target = {},
                                                 std::size_t document_limit = std::dynamic_extent) const;
    // Next action first. Only the head of a scope is checked for current eligibility.
    [[nodiscard]] std::vector<HistoryPreview> history(HistoryDirection direction, std::optional<DocumentKey> target = {}) const;
    SessionChange discard(DocumentKey key);
    // Reload changed saved documents as a single snapshot. A dirty session
    // keeps its drafts and reports a conflict instead of overwriting them.
    SessionChange refresh();
    [[nodiscard]] bool can_undo() const { return can_restore(HistoryDirection::Undo); }
    [[nodiscard]] bool can_redo() const { return can_restore(HistoryDirection::Redo); }

    SessionChange save(DocumentKey key, std::filesystem::path const& destination = {});
    SessionChange save(std::span<DocumentKey const> documents);
    SessionChange save_all();
    assets::AssetId save_scene_as(assets::AssetId id, std::filesystem::path const& destination);
    assets::AssetId relocate_scene(assets::AssetId id, std::filesystem::path const& destination, std::optional<std::string> name = {},
                                   bool duplicate = false);
    void set_startup_scene(assets::AssetId id);
    void delete_scene(assets::AssetId id, assets::AssetId replacement = {});
    void relocate_content(std::filesystem::path const& source, std::filesystem::path const& destination);

private:
    struct AssetChange {
        assets::AssetId                    id;
        std::optional<assets::AssetRecord> before, after;
    };
    struct ActionChange {
        DocumentKey key;
        std::size_t before, after;
    };
    struct Relocation {
        ContentRelocation                                  paths;
        assets::AssetId                                    scene{};
        std::string                                        original_name{}, new_name{};
        std::optional<project::native_files::FileIdentity> identity{};
        std::optional<ContentRelocation>                   folders{};
    };
    struct Transaction {
        std::uint64_t                id = 0;
        std::string                  label;
        std::optional<Relocation>    relocation;
        std::vector<AssetChange>     assets;
        SettingsVersion              settings_before, settings_after;
        std::optional<StartupChoice> startup_before, startup_after;
        std::vector<ActionChange>    actions;
        std::optional<DocumentKey>   inline_host{};
        bool                         discard = false;
        bool                         reordered = false;
        bool                         detach = false;

        [[nodiscard]] bool matches(std::optional<DocumentKey> target) const;
        [[nodiscard]] bool uses_paths_of(Relocation const& move) const;
        [[nodiscard]] std::string title() const;
    };
    struct ActionRevision {
        std::uint64_t action;
        std::size_t   parent;
        bool          detach = false;
    };
    struct FirstSceneSave {
        std::optional<Transaction> move;
        // Pointers to retained edits live only until this save publishes or fails.
        std::vector<std::pair<std::filesystem::path*, std::filesystem::path>> folders;
    };

    [[nodiscard]] NativeProject& require_project();
    [[nodiscard]] bool asset_dirty(assets::AssetId id) const;
    [[nodiscard]] std::vector<assets::AssetId> dirty_assets() const;
    [[nodiscard]] std::uint64_t allocate_version();
    void change_startup(Transaction& transaction, assets::AssetId choice, assets::AssetId deleted = {});
    [[nodiscard]] StartupChoice validate_edit(Transaction const& transaction, assets::AssetDatabase const& database, bool forward) const;
    [[nodiscard]] AssetCatalog apply_assets(Transaction const& transaction, bool forward) const;
    SessionChange perform(Transaction transaction, AssetCatalog database);
    SessionChange commit_edit(SessionEdit edit, bool detach);
    [[nodiscard]] DetachParticipants pending_detaches(ActionCursors const& cursors) const;
    SessionChange apply(Transaction const& transaction, bool forward, AssetCatalog database);
    SessionChange apply_relocation(Transaction& transaction, bool forward, bool initial);
    [[nodiscard]] assets::AssetRecord const* pending_deletion(Transaction const& transaction) const;
    [[nodiscard]] FirstSceneSave stage_first_scene_save(DocumentKey key, SessionScene const& view, std::filesystem::path const& target,
                                                        AssetCatalog& draft);
    [[nodiscard]] HistoryPreview describe(Transaction const& transaction, std::size_t document_limit = std::dynamic_extent) const;
    std::deque<Transaction>::const_reverse_iterator find_restore(HistoryDirection direction, std::optional<DocumentKey> target,
                                                                 HistoryPreview* preview = nullptr,
                                                                 std::size_t     document_limit = std::dynamic_extent) const;
    SessionChange save_documents(std::span<DocumentKey const> requested, std::filesystem::path const& destination = {});
    void track_action(Transaction& transaction, DocumentKey key, std::uint64_t action);

    std::unique_ptr<NativeProject> project_;
    // The live owner advances only after accepting the exact expected write.
    // A worker carries the two ends of that transition across disk I/O.
    mutable SaveTicket                                                     save_position_;
    SaveTicket                                                             save_base_, save_successor_;
    DetachParticipants                                                     frozen_detaches_;
    AssetCatalog                                                           database_ = std::make_shared<assets::AssetDatabase const>();
    AssetCatalog                                                           saved_database_ = database_;
    SettingsVersion                                                        settings_ = std::make_shared<ProjectRenderSettings const>();
    ProjectRenderSettings                                                  saved_settings_;
    StartupChoice                                                          startup_;
    ProjectAssetRevisions                                                  asset_revisions_;
    SceneIds                                                               scene_entity_ids_;
    mutable std::unordered_map<assets::AssetId, bool, assets::AssetIdHash> asset_dirty_cache_;
    AssetDestinations                                                      destinations_;
    mutable SceneViews                                                     scene_views_;
    std::deque<Transaction>                                                undo_, redo_;
    ActionCursors                                                          action_cursors_;
    std::vector<ActionRevision>                                            action_revisions_;
    mutable std::optional<std::size_t>                                     unsaved_actions_;
    std::uint64_t                                                          next_version_ = 1;
};
} // namespace tajs::scene
