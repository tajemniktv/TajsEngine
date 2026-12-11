#include "engine/project/project_authoring_session.h"

#include "engine/entity_graph/native_graph_json.h"
#include "engine/scene/components.h"
#include "engine/scene/composition.h"
#include "engine/scene/document_validation.h"

#include <algorithm>
#include <cwchar>
#include <format>
#include <iterator>
#include <limits>
#include <ranges>
#include <stdexcept>
#include <unordered_set>
#include <utility>

namespace tajs::scene {
namespace {
namespace fs = std::filesystem;
using assets::AssetDatabase;
using assets::AssetId;
using assets::AssetIdHash;
using assets::AssetRecord;
using AssetIds = std::unordered_set<AssetId, AssetIdHash>;

bool same_path(fs::path const& first, fs::path const& second) { return _wcsicmp(first.c_str(), second.c_str()) == 0; }

std::string path_name(fs::path const& path) {
    auto const name = path.stem().u8string();
    return {name.begin(), name.end()};
}

bool changed(AssetRecord const* before, AssetRecord const* after) {
    if (before == after) {
        return false;
    }
    return before == nullptr || after == nullptr || !same_authored_asset(*before, *after);
}

bool authored_changes(AssetRecord const* before, AssetRecord const* after) {
    if (!changed(before, after)) {
        return false;
    }
    if (before == nullptr || after == nullptr || before->kind() != assets::AssetKind::Composition ||
        after->kind() != assets::AssetKind::Composition) {
        return true;
    }
    auto metadata = *after;
    metadata.payload = before->payload;
    metadata.deferred_payload = before->deferred_payload;
    if (!same_authored_asset(*before, metadata)) {
        return true;
    }
    // Undo and Discard retain allocated source identities. That bookkeeping is not
    // an authored edit, but the exact saved comparison must still publish it when
    // saving a dependent Level that can retain overrides for removed members.
    auto first = native_graph_json::encode(before->get<assets::CompositionAsset>()->graph);
    auto second = native_graph_json::encode(after->get<assets::CompositionAsset>()->graph);
    first.erase("next_entity_id");
    second.erase("next_entity_id");
    return first != second || native_graph_json::encode_scene_settings(before->get<assets::CompositionAsset>()->graph) !=
                                  native_graph_json::encode_scene_settings(after->get<assets::CompositionAsset>()->graph);
}

bool asset_render_inputs_changed(AssetRecord const* before, AssetRecord const* after) {
    if (!before || !after) {
        return before != after;
    }
    if (before->shares_payload(*after)) {
        return false;
    }
    auto const* first = before->get<assets::CompositionAsset>();
    auto const* second = after->get<assets::CompositionAsset>();
    return first == nullptr || second == nullptr || !same_render_inputs(first->graph, second->graph);
}

std::optional<AssetRecord> copy_record(AssetRecord const* record) { return record ? std::optional(*record) : std::nullopt; }

template <typename Replacement> AssetCatalog replace_records(AssetCatalog const& base, AssetIds const& ids, Replacement replacement) {
    if (ids.empty()) {
        return base;
    }
    std::vector<AssetRecord> records;
    records.reserve(base->records().size() + ids.size());
    for (auto const& record : base->records()) {
        auto const* next = ids.contains(record.id) ? replacement(record.id) : &record;
        if (next != nullptr) {
            records.push_back(*next);
        }
    }
    std::vector<AssetId> additions;
    for (auto const id : ids) {
        if (base->find(id) == nullptr && replacement(id) != nullptr) {
            additions.push_back(id);
        }
    }
    std::ranges::sort(additions);
    for (auto const id : additions) {
        records.push_back(*replacement(id));
    }
    return std::make_shared<AssetDatabase const>(AssetDatabase::from_records(records));
}

bool depends_on(std::vector<AssetId> pending, AssetDatabase const& database, AssetIds const& roots) {
    AssetIds visited;
    for (std::size_t index = 0; index < pending.size(); ++index) {
        auto const id = pending[index];
        if (roots.contains(id)) {
            return true;
        }
        if (auto const* record = database.find(id); record && visited.insert(id).second) {
            auto const dependencies = record->dependencies();
            pending.insert(pending.end(), dependencies.begin(), dependencies.end());
        }
    }
    return false;
}

void validate_named_level(LevelDocument const& document, std::string_view name, AssetDatabase const& database) {
    try {
        validate_authored_level(document, database);
    } catch (std::exception const& error) {
        throw std::invalid_argument(std::format("Level '{}': {}", name, error.what()));
    }
}

// The saved record satisfies ordinary ID references. Some authored references require a specific slot or texture mode.
class AssetSavePlan {
public:
    AssetSavePlan(AssetDatabase const& saved, AssetDatabase const& draft) : saved_(saved), draft_(draft) {}

    void include(AssetId id) {
        if (changed(saved_.find(id), draft_.find(id)) && selected_.insert(id).second) {
            pending_.push_back(id);
        }
    }

    void level(LevelDocument const& document) {
        for (auto const& instance : document.foliage) {
            require(instance.mesh);
        }
        level(static_cast<EntityWorld const&>(document));
    }

    void level(EntityWorld const& document) {
        for (auto const dependency : graph_asset_references(document)) {
            require(dependency);
        }
        auto const resolved = resolve_compositions(document, draft_);
        for (auto const dependency : graph_asset_references(resolved.graph)) {
            require(dependency);
        }
        resolved.graph.each<StaticMeshComponent>([&](EntityId, StaticMeshComponent const& mesh) {
            for (auto const& material : mesh.materials) {
                require_slot(mesh.mesh, material.slot);
            }
        });
    }

    AssetIds finish() {
        for (std::size_t index = 0; index < pending_.size(); ++index) {
            auto const* record = draft_.find(pending_[index]);
            if (record == nullptr) {
                continue;
            }
            for (auto const dependency : record->dependencies()) {
                require(dependency);
            }
            if (auto const* composition = record->get<assets::CompositionAsset>()) {
                level(composition->graph);
            } else if (auto const* material = record->get<assets::MaterialAsset>()) {
                require_texture_modes(*material, nullptr);
            } else if (auto const* instance = record->get<assets::MaterialInstanceAsset>()) {
                require_texture_modes(instance->overrides, &instance->overridden);
            }
        }
        return std::move(selected_);
    }

private:
    void require(AssetId id) {
        auto const* record = draft_.find(id);
        if (saved_.find(id) == nullptr) {
            if (record == nullptr) {
                throw std::invalid_argument(std::format("The document requires missing asset {}.", assets::asset_id_string(id)));
            }
            include(id);
        }
        // Instance overrides are authored against the current source structure. Save its
        // changed definitions in the same transaction, including nested sources even when
        // their enclosing Composition itself is unchanged.
        if (record && !record->scene_document && record->kind() == assets::AssetKind::Composition &&
            required_compositions_.insert(id).second) {
            include(id);
            level(record->get<assets::CompositionAsset>()->graph);
        }
    }

    void require_slot(AssetId id, std::string_view slot) {
        auto const* saved = saved_.find(id);
        if (!changed(saved, draft_.find(id))) {
            return;
        }
        auto const* mesh = saved ? saved->get<assets::StaticMeshAsset>() : nullptr;
        if (mesh == nullptr || !std::ranges::contains(mesh->slots, slot, &assets::MaterialSlot::identifier)) {
            include(id);
        }
    }

    void require_texture_modes(assets::MaterialAsset const& material, std::bitset<assets::material_property_count> const* overridden) {
        constexpr auto first = static_cast<std::size_t>(assets::MaterialProperty::BaseColorTexture);
        for (std::size_t index = 0; index < material.textures.size(); ++index) {
            constexpr auto normal = static_cast<std::size_t>(assets::MaterialProperty::NormalTexture);
            constexpr auto coat_normal = static_cast<std::size_t>(assets::MaterialProperty::CoatNormalTexture);
            auto const     property = first + index;
            if (property == normal || property == coat_normal || (overridden && !overridden->test(property))) {
                continue;
            }
            auto const  id = material.textures[index].texture;
            auto const* record = saved_.find(id);
            if (record != nullptr && changed(record, draft_.find(id)) && record->kind() == assets::AssetKind::Texture2D &&
                record->texture_compression() == assets::TextureCompression::BC5) {
                include(id);
            }
        }
    }

    AssetDatabase const& saved_;
    AssetDatabase const& draft_;
    AssetIds             selected_;
    AssetIds             required_compositions_;
    std::vector<AssetId> pending_;
};
} // namespace

void ProjectAuthoringSession::reset(std::unique_ptr<NativeProject> project, AssetCatalog database) {
    if (!database) {
        database = project ? std::make_shared<AssetDatabase const>(project->asset_store().load_catalog())
                           : std::make_shared<AssetDatabase const>();
    }
    auto settings = project ? project->descriptor().render_settings : ProjectRenderSettings{};
    auto settings_version = std::make_shared<ProjectRenderSettings const>(settings);
    auto revisions = project ? project_asset_revisions(*project) : ProjectAssetRevisions{};
    project_ = std::move(project);
    database_ = saved_database_ = std::move(database);
    settings_ = std::move(settings_version);
    saved_settings_ = std::move(settings);
    asset_revisions_ = std::move(revisions);
    composition_entity_ids_.clear();
    asset_dirty_cache_.clear();
    levels_.clear();
    scene_views_.clear();
    undo_.clear();
    redo_.clear();
    action_cursors_ = {};
    action_revisions_.clear();
    unsaved_actions_.reset();
    next_version_ = 1;
}

AssetId ProjectAuthoringSession::publish_new_project(fs::path const& path, std::string name, AssetId startup) {
    if (project_) {
        throw std::invalid_argument("A project is already open.");
    }
    if (!startup) {
        auto const available = std::ranges::find_if(levels_, [](auto const& entry) { return entry.second.document != nullptr; });
        if (available != levels_.end()) {
            startup = available->first;
        }
    }
    auto const* level = startup ? &require_level(startup) : nullptr;
    auto const  level_name = level && level->name != "Untitled" ? level->name : "Main";
    auto [project, snapshot] = NativeProject::create(
        path, std::move(name), {.id = startup, .name = level_name, .document = level ? *level->document : LevelDocument{}}, *database_, {});
    if (!startup) {
        startup = add_level(snapshot.level.document, snapshot.level.name, snapshot.path, snapshot.level.id, true);
    }
    auto& published = levels_.at(startup);
    published.path = snapshot.path;
    published.name = snapshot.level.name;
    published.saved = std::move(snapshot);
    published.saved_version = published.version;
    asset_revisions_ = project_asset_revisions(*project);
    project_ = std::move(project);
    saved_database_ = database_;
    asset_dirty_cache_.clear();
    for (auto& [_, cursor] : action_cursors_[static_cast<unsigned>(DocumentKind::Asset)]) {
        cursor.saved = cursor.current;
    }
    auto& level_cursors = action_cursors_[static_cast<unsigned>(DocumentKind::Level)];
    if (auto const found = level_cursors.find(startup); found != level_cursors.end()) {
        found->second.saved = found->second.current;
    }
    unsaved_actions_.reset();
    return startup;
}

SessionLevel const* ProjectAuthoringSession::find_level(AssetId id) const {
    auto const found = levels_.find(id);
    if (found != levels_.end()) {
        return &found->second;
    }
    auto const* record = database_->find(id);
    if (!record || !record->scene_document) {
        return nullptr;
    }
    auto&       view = scene_views_[id];
    auto const& graph = record->get<assets::CompositionAsset>()->graph;
    if (view.document.get() != &graph || view.name != record->name) {
        view.id = id;
        view.name = record->name;
        view.document = std::shared_ptr<LevelDocument const>(record->payload_data(), &graph);
    }
    if (project_) {
        auto const& store = project_->asset_store();
        if (auto const* entry = store.find(id)) {
            view.path = entry->path;
        } else {
            auto filename = assets::native_asset_filename(record->name);
            filename.replace_extension(L".tscene");
            view.path = store.asset_folder_path(record->folder) / filename;
        }
    }
    return &view;
}

bool ProjectAuthoringSession::is_scene(AssetId id) const {
    auto const* record = database_->find(id);
    auto const* saved = saved_database_->find(id);
    return (record && record->scene_document) || (saved && saved->scene_document);
}

SessionLevel& ProjectAuthoringSession::require_level(AssetId id) {
    auto const found = levels_.find(id);
    if (found == levels_.end() || !found->second.document) {
        throw std::invalid_argument("The Level draft is unavailable.");
    }
    return found->second;
}

NativeProject& ProjectAuthoringSession::require_project() {
    if (!project_) {
        throw std::invalid_argument("Open or create a native project first.");
    }
    return *project_;
}

std::uint64_t ProjectAuthoringSession::allocate_version() {
    if (next_version_ == std::numeric_limits<std::uint64_t>::max()) {
        throw std::overflow_error("Authoring revisions exhausted.");
    }
    return next_version_++;
}

AssetId ProjectAuthoringSession::add_level(LevelDocument document, std::string name, fs::path path, AssetId id, bool pristine) {
    if (document.composition_projection) {
        throw std::invalid_argument("Store linked Composition edits before adding a Level draft.");
    }
    if (project_ && !path.empty() && is_native_scene(path)) {
        if (!project_->descriptor().scene_format) {
            throw std::invalid_argument("Upgrade the project before creating a .tscene file.");
        }
        auto       catalog = std::make_shared<AssetDatabase>(*database_);
        auto const folder = project_->asset_store().asset_folder(fs::absolute(path.parent_path()));
        auto const created = catalog->create_with_id(id ? id : assets::new_asset_id(), std::move(name),
                                                     assets::CompositionAsset{std::move(document)}, folder);
        commit({.database = std::move(catalog)});
        return created;
    }
    if (project_ && !path.empty()) {
        path = project_->checked_level_path(path);
    }
    if (name.empty()) {
        throw std::invalid_argument("Enter a Level name.");
    }
    if (!path.empty() &&
        std::ranges::any_of(levels_, [&](auto const& entry) { return entry.second.document && same_path(entry.second.path, path); })) {
        throw std::invalid_argument("A Level is already open at that path.");
    }
    validate_authored_level(document, *database_);
    if (!id) {
        id = assets::new_asset_id();
    }
    SessionLevel level;
    level.id = id;
    level.name = std::move(name);
    level.path = std::move(path);
    level.version = allocate_version();
    level.saved_version = pristine ? level.version : 0;
    level.next_entity_id = document.next_entity_id;
    level.document = std::make_shared<LevelDocument const>(std::move(document));
    auto const [entry, inserted] = levels_.try_emplace(id, std::move(level));
    if (!inserted) {
        throw std::invalid_argument("A Level already has that identity.");
    }
    if (!pristine) {
        try {
            auto&       added = entry->second;
            Transaction transaction;
            transaction.levels.push_back({id, {nullptr, 0}, {std::move(added.document), std::exchange(added.version, 0)}});
            perform(std::move(transaction), {});
        } catch (...) {
            levels_.erase(id);
            throw;
        }
    }
    return id;
}

AssetId ProjectAuthoringSession::open_level(fs::path const& path) {
    auto&      project = require_project();
    auto const checked = project.checked_level_path(path);
    for (auto const& [id, level] : levels_) {
        if (level.document && same_path(level.path, checked)) {
            return id;
        }
    }
    return open_level(project.read_level(checked));
}

SessionChange ProjectAuthoringSession::refresh() {
    auto&                   project = require_project();
    ProjectAuthoringSession next;
    SessionChange           change;
    // Hold the project lock through discovery, reads, and validation. Swap the
    // session after releasing it so that the lock owner is still alive.
    project.asset_store().with_read_lock([&] {
        auto current = std::make_unique<NativeProject>(project.path());
        if (current->descriptor().id != project.descriptor().id) {
            throw std::runtime_error("The project identity changed on disk. Reopen the project.");
        }
        for (auto const id : project.changed_assets(*current)) {
            auto const* entry = current->asset_store().find(id);
            change.documents.push_back(
                {(entry && entry->metadata.scene_document) || is_scene(id) ? DocumentKind::Scene : DocumentKind::Asset, id});
        }
        if (!project.same_descriptor(*current)) {
            change.documents.push_back(*settings_document());
        }
        auto const                       entries = current->levels();
        std::vector<NativeLevelSnapshot> snapshots;
        for (auto const& [id, level] : levels_) {
            if (!level.saved) {
                continue;
            }
            auto const entry = std::ranges::find(entries, id, [](auto const& item) { return item.metadata.id; });
            if (entry == entries.end()) {
                change.documents.push_back({DocumentKind::Level, id});
                continue;
            }
            auto snapshot = current->read_level(entry->path);
            if (snapshot.path != level.saved->path || snapshot.contents != level.saved->contents) {
                change.documents.push_back({DocumentKind::Level, id});
            }
            snapshots.push_back(std::move(snapshot));
        }
        if (change.documents.empty()) {
            return;
        }
        if (dirty()) {
            throw std::runtime_error("The project changed on disk. Save or discard your drafts before refreshing.");
        }
        next.reset(std::move(current));
        for (auto& snapshot : snapshots) {
            next.open_level(std::move(snapshot));
        }
    });
    if (!change.documents.empty()) {
        change.render_inputs = change.documents;
        *this = std::move(next);
    }
    return change;
}

AssetId ProjectAuthoringSession::open_level(NativeLevelSnapshot snapshot) {
    auto const id = snapshot.level.id;
    if (is_native_scene(snapshot.path)) {
        if (!is_scene(id)) {
            throw std::invalid_argument("The Scene changed on disk. Refresh the project before opening it.");
        }
        return id;
    }
    if (auto const* existing = find_level(id); existing && existing->document) {
        if (!same_path(existing->path, snapshot.path)) {
            throw std::invalid_argument("Two Level paths use the same identity.");
        }
        return id;
    }
    auto const created = add_level(snapshot.level.document, snapshot.level.name, snapshot.path, id, true);
    levels_.at(created).saved = std::move(snapshot);
    return created;
}

std::vector<AssetId> ProjectAuthoringSession::dirty_assets() const {
    std::vector<AssetId> ids;
    if (database_ == saved_database_) {
        return ids;
    }
    for (auto const& record : database_->records()) {
        if (asset_dirty(record.id)) {
            ids.push_back(record.id);
        }
    }
    for (auto const& saved : saved_database_->records()) {
        if (database_->find(saved.id) == nullptr) {
            ids.push_back(saved.id);
        }
    }
    std::ranges::sort(ids);
    return ids;
}

bool ProjectAuthoringSession::asset_dirty(AssetId id) const {
    if (auto const found = asset_dirty_cache_.find(id); found != asset_dirty_cache_.end()) {
        return found->second;
    }
    auto const dirty = authored_changes(saved_database_->find(id), database_->find(id));
    asset_dirty_cache_.emplace(id, dirty);
    return dirty;
}

bool ProjectAuthoringSession::assets_dirty() const {
    if (database_ == saved_database_) {
        return false;
    }
    return database_->records().size() != saved_database_->records().size() ||
           std::ranges::any_of(database_->records(), [&](auto const& record) { return asset_dirty(record.id); });
}

bool ProjectAuthoringSession::dirty(DocumentKey key) const {
    if (key.kind == DocumentKind::Asset || (key.kind == DocumentKind::Level && is_scene(key.id))) {
        return asset_dirty(key.id);
    }
    if (key.kind == DocumentKind::ProjectSettings) {
        return settings_document() == key && settings_dirty();
    }
    auto const* level = find_level(key.id);
    return level != nullptr && level->version != level->saved_version;
}

bool ProjectAuthoringSession::dirty() const {
    return settings_dirty() || assets_dirty() ||
           std::ranges::any_of(levels_, [&](auto const& entry) { return dirty({DocumentKind::Level, entry.first}); });
}

std::size_t ProjectAuthoringSession::unsaved_actions() const {
    if (unsaved_actions_) {
        return *unsaved_actions_;
    }
    // Each document has a revision path to its saved state. Count a transaction
    // only once even if it touched multiple documents.
    std::unordered_set<std::uint64_t> actions;
    for (unsigned kind = 0; kind < action_cursors_.size(); ++kind) {
        for (auto const& [id, cursor] : action_cursors_[kind]) {
            if (cursor.current == cursor.saved || !dirty({static_cast<DocumentKind>(kind), id})) {
                continue;
            }
            auto current = cursor.current;
            auto saved = cursor.saved;
            while (current != saved) {
                auto&       later = current > saved ? current : saved;
                auto const& revision = action_revisions_[later - 1];
                actions.insert(revision.action);
                later = revision.parent;
            }
        }
    }
    unsaved_actions_ = actions.size();
    return *unsaved_actions_;
}

void ProjectAuthoringSession::track_action(Transaction& transaction, DocumentKey key, std::uint64_t action) {
    auto& cursor = action_cursors_[static_cast<unsigned>(key.kind)][key.id];
    action_revisions_.push_back({action, cursor.current});
    transaction.actions.push_back({key, cursor.current, action_revisions_.size()});
}

SessionChange ProjectAuthoringSession::commit(SessionEdit edit) {
    Transaction transaction;
    transaction.history_owner = edit.history_owner;
    auto const stage_level = [&](AssetId id, LevelDocument document) {
        if (document.composition_projection) {
            throw std::invalid_argument("Store linked Composition edits before committing a Level draft.");
        }
        if (is_scene(id)) {
            auto catalog = std::make_shared<AssetDatabase>(edit.database ? *edit.database : *database_);
            catalog->replace(id, assets::CompositionAsset{std::move(document)});
            edit.database = std::move(catalog);
            return;
        }
        auto const& level = require_level(id);
        if (std::ranges::contains(transaction.levels, id, &LevelChange::id)) {
            throw std::invalid_argument("A transaction may stage a Level only once.");
        }
        document.next_entity_id = std::max(level.next_entity_id, document.next_entity_id);
        transaction.levels.push_back({.id = id,
                                      .before = {level.document, level.version},
                                      .after = {std::make_shared<LevelDocument const>(std::move(document)), allocate_version()}});
    };
    if (edit.document) {
        stage_level(edit.level, std::move(*edit.document));
    }
    for (auto& [id, document] : edit.additional_levels) {
        stage_level(id, std::move(document));
    }
    if (edit.database && edit.database != database_) {
        if (project_ && project_->descriptor().scene_format) {
            AssetIds                                              canonical;
            std::unordered_map<AssetId, AssetRecord, AssetIdHash> updated;
            for (auto const& record : edit.database->records()) {
                if (!record.scene_document && !database_->find(record.id) && record.kind() == assets::AssetKind::Composition) {
                    auto scene = record;
                    scene.scene_document = true;
                    canonical.insert(scene.id);
                    updated.emplace(scene.id, std::move(scene));
                }
            }
            edit.database = replace_records(edit.database, canonical, [&](AssetId id) { return &updated.at(id); });
        }
        for (auto const& record : edit.database->records()) {
            auto const* old = database_->find(record.id);
            if (changed(old, &record)) {
                transaction.assets.push_back({record.id, copy_record(old), record});
            }
        }
        for (auto const& record : database_->records()) {
            if (edit.database->find(record.id) == nullptr) {
                transaction.assets.push_back({record.id, record, std::nullopt});
            }
        }
        if (!transaction.assets.empty()) {
            edit.database->validate();
        } else {
            edit.database.reset();
        }
    }
    if (edit.settings && *edit.settings != settings()) {
        static_cast<void>(require_project());
        validate_project_render_settings(*edit.settings);
        transaction.settings_before = settings_;
        transaction.settings_after = std::make_shared<ProjectRenderSettings const>(std::move(*edit.settings));
    }
    return perform(std::move(transaction), std::move(edit.database));
}

AssetCatalog ProjectAuthoringSession::apply_assets(Transaction const& transaction, bool forward) const {
    AssetIds                                                     ids;
    std::unordered_map<AssetId, AssetRecord const*, AssetIdHash> replacements;
    for (auto const& change : transaction.assets) {
        ids.insert(change.id);
        auto const& value = forward ? change.after : change.before;
        // A discard can be redone after the restored draft has been saved.
        auto const* record = forward && transaction.discard ? saved_database_->find(change.id) : value ? &*value : nullptr;
        replacements.emplace(change.id, record);
    }
    return replace_records(database_, ids, [&](AssetId id) { return replacements.at(id); });
}

void ProjectAuthoringSession::validate_edit(Transaction const& transaction, std::span<LevelVersion const> versions,
                                            AssetDatabase const& database) const {
    AssetIds assets_changed;
    AssetIds compositions_changed;
    for (auto const& edit : transaction.assets) {
        auto const* previous = database_->find(edit.id);
        auto const* next = database.find(edit.id);
        if (previous && next && previous->kind() != next->kind()) {
            throw std::invalid_argument("An existing asset cannot change type.");
        }
        if (previous && (!next || asset_edit_affects_graph_validation(*previous, *next))) {
            assets_changed.insert(edit.id);
        }
        if (next && next->kind() == assets::AssetKind::Composition && (!previous || !previous->shares_payload(*next))) {
            compositions_changed.insert(edit.id);
        }
    }
    if (!assets_changed.empty() || !compositions_changed.empty()) {
        for (auto const& record : database.records()) {
            if (record.kind() == assets::AssetKind::Composition &&
                (compositions_changed.contains(record.id) ||
                 (!assets_changed.empty() && depends_on(record.dependencies(), database, assets_changed)))) {
                try {
                    validate_authored_level(record.get<assets::CompositionAsset>()->graph, database);
                } catch (std::invalid_argument const& error) {
                    throw std::invalid_argument(std::format("Composition '{}': {}", record.name, error.what()));
                }
            }
        }
    }
    for (auto const& [id, level] : levels_) {
        auto const  edit = std::ranges::find(transaction.levels, id, &LevelChange::id);
        bool const  level_changed = edit != transaction.levels.end();
        auto const& document =
            level_changed ? versions[static_cast<std::size_t>(edit - transaction.levels.begin())].document : level.document;
        if (document &&
            (level_changed || (!assets_changed.empty() && depends_on(graph_asset_references(*document), database, assets_changed)))) {
            validate_named_level(*document, level.name, database);
        }
    }

    if (project_ && !assets_changed.empty()) {
        project_->asset_store().with_read_lock([&] {
            for (auto const& entry : project_->levels()) {
                if (!is_native_scene(entry.path) && !levels_.contains(entry.metadata.id) &&
                    depends_on(entry.metadata.dependencies, database, assets_changed)) {
                    auto const snapshot = project_->read_level(entry.path);
                    validate_named_level(snapshot.level.document, entry.metadata.name, database);
                }
            }
        });
    }
}

SessionChange ProjectAuthoringSession::perform(Transaction transaction, AssetCatalog database) {
    if (transaction.levels.empty() && transaction.assets.empty() && !transaction.settings_before) {
        return {};
    }
    auto const first_revision = action_revisions_.size();
    try {
        auto const action = allocate_version();
        for (auto const& level : transaction.levels) {
            track_action(transaction, {DocumentKind::Level, level.id}, action);
        }
        for (auto const& asset : transaction.assets) {
            auto const kind = (asset.before && asset.before->scene_document) || (asset.after && asset.after->scene_document)
                                  ? DocumentKind::Scene
                                  : DocumentKind::Asset;
            track_action(transaction, {kind, asset.id}, action);
        }
        if (transaction.settings_before && project_) {
            track_action(transaction, {DocumentKind::ProjectSettings, project_->descriptor().id}, action);
        }
        undo_.push_back(std::move(transaction));
    } catch (...) {
        action_revisions_.resize(first_revision);
        throw;
    }
    try {
        auto change = apply(undo_.back(), true, std::move(database));
        if (constexpr std::size_t history_limit = 64; undo_.size() > history_limit) {
            undo_.pop_front();
        }
        redo_.clear();
        return change;
    } catch (...) {
        undo_.pop_back();
        action_revisions_.resize(first_revision);
        throw;
    }
}

SessionChange ProjectAuthoringSession::apply(Transaction const& transaction, bool forward, AssetCatalog database) {
    if (!database) {
        database = apply_assets(transaction, forward);
    }
    std::optional<decltype(composition_entity_ids_)> composition_ids;
    if (!transaction.assets.empty()) {
        // Source IDs name inherited members in other documents. Rewinding history
        // must not let a later edit allocate an identity retained by an override.
        composition_ids = composition_entity_ids_;
        AssetIds                                              corrected;
        std::unordered_map<AssetId, AssetRecord, AssetIdHash> replacements;
        for (auto const& edit : transaction.assets) {
            auto const* previous = database_->find(edit.id);
            auto const* next = database->find(edit.id);
            auto const* first = previous ? previous->get<assets::CompositionAsset>() : nullptr;
            auto const* second = next ? next->get<assets::CompositionAsset>() : nullptr;
            if (first == nullptr && second == nullptr) {
                continue;
            }
            auto& high_water = (*composition_ids)[edit.id];
            if (first != nullptr) {
                high_water = std::max(high_water, first->graph.next_entity_id);
            }
            if (second != nullptr) {
                high_water = std::max(high_water, second->graph.next_entity_id);
                if (second->graph.next_entity_id < high_water) {
                    auto composition = *second;
                    composition.graph.next_entity_id = high_water;
                    auto record = *next;
                    record.payload = std::make_shared<assets::AssetPayload const>(std::move(composition));
                    record.deferred_payload.reset();
                    corrected.insert(edit.id);
                    replacements.emplace(edit.id, std::move(record));
                }
            }
        }
        database = replace_records(database, corrected, [&](AssetId id) { return &replacements.at(id); });
    }
    SessionChange             result;
    std::vector<LevelVersion> versions;
    versions.reserve(transaction.levels.size());
    result.documents.reserve(transaction.levels.size() + transaction.assets.size());
    for (auto const& edit : transaction.levels) {
        auto const& level = levels_.at(edit.id);
        auto        state = forward ? edit.after : edit.before;
        if (forward && transaction.discard) {
            auto saved = level.saved ? std::make_shared<LevelDocument const>(level.saved->level.document) : nullptr;
            state = {std::move(saved), level.saved_version};
        }
        if (state.document && state.document->next_entity_id < level.next_entity_id) {
            auto document = *state.document;
            document.next_entity_id = level.next_entity_id;
            state.document = std::make_shared<LevelDocument const>(std::move(document));
        }
        DocumentKey const key{DocumentKind::Level, edit.id};
        result.documents.push_back(key);
        if (level.document != state.document &&
            (!level.document || !state.document || !same_render_inputs(*level.document, *state.document))) {
            result.render_inputs.push_back(key);
        }
        versions.push_back(std::move(state));
    }
    validate_edit(transaction, versions, *database);
    for (auto const& edit : transaction.assets) {
        auto const kind = (edit.before && edit.before->scene_document) || (edit.after && edit.after->scene_document) ? DocumentKind::Scene
                                                                                                                     : DocumentKind::Asset;
        DocumentKey const key{kind, edit.id};
        result.documents.push_back(key);
        if (asset_render_inputs_changed(database_->find(edit.id), database->find(edit.id))) {
            result.render_inputs.push_back(key);
        }
    }
    auto next_settings = settings_;
    if (transaction.settings_before) {
        next_settings = forward ? transaction.settings_after : transaction.settings_before;
        if (forward && transaction.discard) {
            next_settings = std::make_shared<ProjectRenderSettings const>(saved_settings_);
        }
        if (*next_settings != *settings_) {
            auto const key = settings_document().value();
            result.documents.push_back(key);
            if (next_settings->values != settings_->values) {
                result.render_inputs.push_back(key);
            }
        }
    }
    for (std::size_t index = 0; index < transaction.levels.size(); ++index) {
        auto& level = levels_.at(transaction.levels[index].id);
        auto& state = versions[index];
        if (state.document) {
            level.next_entity_id = state.document->next_entity_id;
        }
        level.document = std::move(state.document);
        level.version = state.version;
    }
    if (database_ != database) {
        asset_dirty_cache_.clear();
    }
    database_ = std::move(database);
    if (composition_ids) {
        composition_entity_ids_.swap(*composition_ids);
    }
    settings_ = std::move(next_settings);
    for (auto const& action : transaction.actions) {
        auto& cursor = action_cursors_[static_cast<unsigned>(action.key.kind)].at(action.key.id);
        cursor.current = forward ? (transaction.discard ? cursor.saved : action.after) : action.before;
    }
    unsaved_actions_.reset();
    return result;
}

std::deque<ProjectAuthoringSession::Transaction>::const_reverse_iterator
ProjectAuthoringSession::find_restore(std::deque<Transaction> const& history, std::optional<DocumentKey> target) {
    if (!target) {
        return history.rbegin();
    }
    auto const found = std::ranges::find_if(history | std::views::reverse, [&](Transaction const& transaction) {
        return std::ranges::contains(transaction.actions, *target, &ActionChange::key);
    });
    if (found != history.rend() && found->actions.size() == 1) {
        return found;
    }
    if (found != history.rend() && found->history_owner == target && std::none_of(history.rbegin(), found, [&](Transaction const& later) {
            return std::ranges::any_of(later.actions, [&](ActionChange const& action) {
                return std::ranges::contains(found->actions, action.key, &ActionChange::key);
            });
        })) {
        return found;
    }
    return history.rend();
}

bool ProjectAuthoringSession::can_restore(HistoryDirection direction, std::optional<DocumentKey> target) const {
    auto const& history = direction == HistoryDirection::Redo ? redo_ : undo_;
    return find_restore(history, target) != history.rend();
}

SessionChange ProjectAuthoringSession::restore(HistoryDirection direction, std::optional<DocumentKey> target) {
    bool const forward = direction == HistoryDirection::Redo;
    auto&      from = forward ? redo_ : undo_;
    auto&      to = forward ? undo_ : redo_;
    auto const found = find_restore(from, target);
    if (found == from.crend()) {
        return {};
    }
    auto const transaction = from.begin() + std::distance(from.cbegin(), std::prev(found.base()));
    to.emplace_back();
    try {
        auto result = apply(*transaction, forward, {});
        to.back() = std::move(*transaction);
        from.erase(transaction);
        return result;
    } catch (...) {
        to.pop_back();
        throw;
    }
}

SessionChange ProjectAuthoringSession::discard(DocumentKey key) {
    if (!dirty(key)) {
        return {};
    }
    Transaction transaction;
    transaction.discard = true;
    if (key.kind == DocumentKind::Level && !is_scene(key.id)) {
        auto const& level = levels_.at(key.id);
        transaction.levels.push_back({key.id, {level.document, level.version}, {}});
    } else if (key.kind == DocumentKind::ProjectSettings) {
        transaction.settings_before = settings_;
    } else {
        transaction.assets.push_back({key.id, copy_record(database_->find(key.id)), std::nullopt});
    }
    return perform(std::move(transaction), {});
}

SessionChange ProjectAuthoringSession::save(DocumentKey key, fs::path const& destination) {
    return save_documents(std::span(&key, 1U), destination);
}

SessionChange ProjectAuthoringSession::save(std::span<DocumentKey const> documents) { return save_documents(documents); }

SessionChange ProjectAuthoringSession::save_all() {
    std::vector<DocumentKey> requested;
    for (auto const& [id, _] : levels_) {
        if (dirty({DocumentKind::Level, id})) {
            requested.push_back({DocumentKind::Level, id});
        }
    }
    std::ranges::sort(requested, {}, &DocumentKey::id);
    for (auto const id : dirty_assets()) {
        requested.push_back({DocumentKind::Asset, id});
    }
    if (auto const settings = settings_document(); settings && dirty(*settings)) {
        requested.push_back(*settings);
    }
    return save_documents(requested);
}

SessionChange ProjectAuthoringSession::save_documents(std::span<DocumentKey const> requested, fs::path const& destination) {
    auto& project = require_project();
    struct LevelWrite {
        AssetId                            id;
        std::optional<NativeLevelSnapshot> snapshot;
        fs::path                           path;
        std::string                        name;
    };
    std::vector<LevelWrite>                   level_writes;
    std::vector<project::NativeDocumentWrite> documents;
    AssetSavePlan                             plan(*saved_database_, *database_);
    SessionChange                             result;
    std::optional<ProjectRenderSettings>      next_settings;
    for (auto const key : requested) {
        if (key.kind == DocumentKind::ProjectSettings) {
            if (settings_document() != key || !destination.empty()) {
                throw std::invalid_argument("The project settings document does not match the open project.");
            }
            if (dirty(key) && !next_settings) {
                next_settings = settings();
                documents.push_back(project.settings_write(*next_settings));
                result.documents.push_back(key);
            }
            continue;
        }
        bool const scene = is_scene(key.id);
        if (key.kind == DocumentKind::Asset || scene) {
            auto const* opened = scene && !destination.empty() ? find_level(key.id) : nullptr;
            if (!destination.empty() && (!opened || !same_path(opened->path, project.checked_level_path(destination)))) {
                throw std::invalid_argument("Move or rename the asset to change its destination.");
            }
            if (!database_->find(key.id) && !saved_database_->find(key.id)) {
                throw std::invalid_argument("The asset document does not exist.");
            }
            plan.include(key.id);
            continue;
        }
        auto const* opened = find_level(key.id);
        if (!opened) {
            throw std::invalid_argument("The Level draft is unavailable.");
        }
        auto const& level = *opened;
        if (!level.document) {
            if (level.saved && destination.empty() && project.descriptor().startup_level != key.id) {
                documents.push_back({.path = {},
                                     .expected_contents = level.saved->contents,
                                     .contents = {},
                                     .previous_path = project.checked_level_path(level.saved->path)});
                level_writes.push_back({key.id, std::nullopt, level.path, level.name});
                result.documents.push_back(key);
                continue;
            }
            throw std::invalid_argument("The Level draft is unavailable.");
        }
        if (level.saved && !dirty(key) && destination.empty()) {
            continue;
        }
        auto const path = project.checked_level_path(destination.empty() ? level.path : destination);
        if (level.saved && !same_path(path, level.saved->path)) {
            throw std::invalid_argument("Use Save As or Move to change the file of a saved Level.");
        }
        if (std::ranges::any_of(levels_, [&](auto const& entry) {
                return entry.first != level.id && entry.second.document && same_path(entry.second.path, path);
            })) {
            throw std::invalid_argument("Another Level draft uses the save destination.");
        }
        plan.level(*level.document);
        auto prepared = prepare_level_save(project, path, *level.document, level.saved ? &*level.saved : nullptr, level.id);
        documents.push_back(prepared.write);
        auto name = prepared.level.name;
        level_writes.push_back({level.id, prepared.take_snapshot(), path, std::move(name)});
        result.documents.push_back(key);
    }
    auto const selected = plan.finish();
    auto       baseline = replace_records(saved_database_, selected, [&](AssetId id) { return database_->find(id); });
    auto       sorted = std::vector<AssetId>(selected.begin(), selected.end());
    std::ranges::sort(sorted);
    for (auto const id : sorted) {
        result.documents.push_back({is_scene(id) ? DocumentKind::Scene : DocumentKind::Asset, id});
    }
    if (result.documents.empty()) {
        return {};
    }

    write_project_changes(project, *saved_database_, *baseline, asset_revisions_, documents);
    saved_database_ = std::move(baseline);
    asset_dirty_cache_.clear();
    for (auto& write : level_writes) {
        auto& level = levels_.at(write.id);
        level.saved = std::move(write.snapshot);
        level.path = std::move(write.path);
        level.name = std::move(write.name);
        level.saved_version = level.version;
    }
    if (next_settings) {
        saved_settings_ = std::move(*next_settings);
    }
    for (auto const key : result.documents) {
        auto& cursors = action_cursors_[static_cast<unsigned>(key.kind)];
        if (auto const found = cursors.find(key.id); found != cursors.end()) {
            found->second.saved = found->second.current;
        }
    }
    unsaved_actions_.reset();
    return result;
}

AssetId ProjectAuthoringSession::save_level_as(AssetId id, fs::path const& destination) {
    auto const path = require_project().checked_level_path(destination);
    if (is_scene(id)) {
        auto const* scene = find_level(id);
        if (!scene || !is_native_scene(path)) {
            throw std::invalid_argument("Save a Scene to a .tscene file.");
        }
        if (same_path(scene->path, path)) {
            save({DocumentKind::Asset, id});
            return id;
        }
        if (fs::exists(path)) {
            throw std::invalid_argument("Choose an unused Scene destination.");
        }
        auto const copy = add_level(*scene->document, path_name(path), path);
        save({DocumentKind::Asset, copy});
        return copy;
    }
    auto const& level = require_level(id);
    if (!level.saved || same_path(level.path, path)) {
        save({DocumentKind::Level, id}, path);
        return id;
    }
    auto const fork = add_level(*level.document, path_name(path), path, {}, true);
    try {
        save({DocumentKind::Level, fork});
    } catch (...) {
        levels_.erase(fork);
        throw;
    }
    return fork;
}

NativeLevelSnapshot ProjectAuthoringSession::saved_level(AssetId id) {
    if (auto const entry = levels_.find(id); entry != levels_.end()) {
        auto const* level = &entry->second;
        if (!level->saved) {
            throw std::invalid_argument("Save the Level before changing its file.");
        }
        return *level->saved;
    }
    auto&      project = require_project();
    auto const entries = project.levels();
    auto const found = std::ranges::find_if(entries, [id](auto const& entry) { return entry.metadata.id == id; });
    if (found == entries.end()) {
        throw std::invalid_argument("The Level no longer exists in this project.");
    }
    auto snapshot = project.read_level(found->path);
    if (snapshot.level.id != id) {
        throw std::invalid_argument("The Level's identity changed on disk.");
    }
    return snapshot;
}

AssetId ProjectAuthoringSession::relocate_level(AssetId id, fs::path const& destination, std::optional<std::string> name, bool duplicate) {
    auto&      project = require_project();
    auto const path = project.checked_level_path(destination);
    auto const source = saved_level(id);
    if (is_scene(id)) {
        if (!is_native_scene(path) || dirty({DocumentKind::Asset, id})) {
            throw std::invalid_argument("Save the Scene before moving it to a .tscene path.");
        }
        auto       catalog = std::make_shared<AssetDatabase>(*database_);
        auto const next_name = name.value_or(path_name(path));
        auto const next_id = duplicate ? catalog->duplicate(id, next_name) : id;
        if (!duplicate && name) {
            catalog->rename(id, next_name);
        }
        catalog->move(next_id, project.asset_store().asset_folder(path.parent_path()));
        commit({.database = std::move(catalog)});
        save({DocumentKind::Asset, next_id});
        return next_id;
    }
    if (duplicate && dirty({DocumentKind::Level, id})) {
        throw std::invalid_argument("Save the Level's changes before duplicating it.");
    }
    if (!duplicate && path == source.path && (!name || *name == source.level.name)) {
        return id;
    }
    if (std::ranges::any_of(
            levels_, [&](auto const& entry) { return entry.first != id && entry.second.document && same_path(entry.second.path, path); })) {
        throw std::invalid_argument("Another Level draft uses the destination.");
    }
    auto       prepared = duplicate ? prepare_level_duplicate(project, source, path, std::move(name))
                                    : prepare_level_relocation(project, source, path, std::move(name));
    auto const published_id = prepared.level.id;
    auto       updated_name = prepared.level.name;
    auto       updated_path = prepared.write.path;
    write_project_changes(project, *saved_database_, *saved_database_, asset_revisions_, std::span(&prepared.write, 1U));
    auto const found = levels_.find(id);
    if (!duplicate && found != levels_.end()) {
        auto& level = found->second;
        level.saved = prepared.take_snapshot();
        level.path = std::move(updated_path);
        level.name = std::move(updated_name);
    }
    return published_id;
}

void ProjectAuthoringSession::set_startup_level(AssetId id) { require_project().set_startup_level(id); }

void ProjectAuthoringSession::delete_level(AssetId id, AssetId replacement) {
    auto& project = require_project();
    if (dirty({DocumentKind::Level, id})) {
        throw std::invalid_argument("Save or undo the Level's changes before deleting it.");
    }
    if (is_scene(id) && !database_->references_to(id).empty()) {
        throw std::invalid_argument("A Scene draft still links to this Scene.");
    }
    project.delete_level(saved_level(id), replacement);
    if (is_scene(id)) {
        auto const remove = [](AssetId) -> AssetRecord const* { return nullptr; };
        saved_database_ = replace_records(saved_database_, AssetIds{id}, remove);
        database_ = replace_records(database_, AssetIds{id}, remove);
        asset_dirty_cache_.erase(id);
        scene_views_.erase(id);
        auto const affected = [id](Transaction const& transaction) {
            return std::ranges::contains(transaction.assets, id, &AssetChange::id);
        };
        std::erase_if(undo_, affected);
        std::erase_if(redo_, affected);
    }
    levels_.erase(id);
    action_cursors_[static_cast<unsigned>(DocumentKind::Level)].erase(id);
    unsaved_actions_.reset();
    auto const affected = [id](Transaction const& transaction) { return std::ranges::contains(transaction.levels, id, &LevelChange::id); };
    // Transactions touching the deleted Level cannot be replayed atomically; preserve independent object history.
    std::erase_if(undo_, affected);
    std::erase_if(redo_, affected);
}

void ProjectAuthoringSession::relocate_content_folder(fs::path const& source, fs::path const& destination) {
    auto&      project = require_project();
    auto const from = project.checked_content_path(source);
    auto const to = project.checked_content_path(destination);
    auto&      store = project.asset_store();
    auto const moved = [&](fs::path const& path) { return project::native_files::path_after_folder_move(path, from, to); };
    auto const inside = [&](auto const& entry) { return moved(entry.path).has_value(); };
    if ((assets_dirty() || std::ranges::any_of(levels_, [&](auto const& entry) { return dirty({DocumentKind::Level, entry.first}); })) &&
        (std::ranges::any_of(store.entries(), inside) || std::ranges::any_of(project.levels(), inside))) {
        throw std::invalid_argument("Save project assets and Level drafts before moving a folder containing native documents.");
    }

    std::vector<std::pair<fs::path*, fs::path>> paths;
    auto const                                  stage_path = [&](fs::path& path) {
        if (!path.empty()) {
            if (auto next = moved(path)) {
                paths.emplace_back(&path, std::move(*next));
            }
        }
    };
    std::vector<NativeLevelSnapshot const*> opened;
    for (auto& [_, level] : levels_) {
        stage_path(level.path);
        if (level.saved) {
            stage_path(level.saved->path);
            opened.push_back(&*level.saved);
        }
    }
    auto const moved_folder = [&](AssetRecord const& record) -> std::optional<fs::path> {
        auto target = moved(store.asset_folder_path(record.folder));
        return target ? std::optional(store.asset_folder(*target)) : std::nullopt;
    };
    auto const stage_catalog = [&](AssetCatalog const& catalog) -> AssetCatalog {
        AssetIds                 requested;
        std::vector<AssetRecord> replacements;
        for (auto const& record : catalog->records()) {
            if (auto folder = moved_folder(record)) {
                auto& copy = replacements.emplace_back(record);
                copy.folder = std::move(*folder);
                requested.insert(copy.id);
            }
        }
        return replace_records(catalog, requested, [&](AssetId id) { return &*std::ranges::find(replacements, id, &AssetRecord::id); });
    };
    auto draft = stage_catalog(database_);
    auto baseline = saved_database_ == database_ ? draft : stage_catalog(saved_database_);
    for (auto* history : {&undo_, &redo_}) {
        for (auto& transaction : *history) {
            for (auto& edit : transaction.assets) {
                for (auto* record : {&edit.before, &edit.after}) {
                    if (*record) {
                        if (auto folder = moved_folder(**record)) {
                            paths.emplace_back(&(*record)->folder, std::move(*folder));
                        }
                    }
                }
            }
        }
    }
    project.relocate_content_folder(from, to, opened);
    database_ = std::move(draft);
    saved_database_ = std::move(baseline);
    asset_dirty_cache_.clear();
    for (auto& [path, target] : paths) {
        path->swap(target);
    }
}
} // namespace tajs::scene
