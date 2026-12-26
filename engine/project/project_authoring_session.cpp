#include "engine/project/project_authoring_session.h"
#include "engine/project/source_relocation.h"

#include "engine/entity_graph/native_graph_json.h"
#include "engine/scene/components.h"
#include "engine/scene/scene_instances.h"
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
constexpr std::size_t history_limit = 64;

void visit_action_path(auto const& revisions, std::size_t current, std::size_t saved, auto visit) {
    while (current != saved) {
        auto&       later = current > saved ? current : saved;
        auto const& revision = revisions[later - 1];
        visit(revision);
        later = revision.parent;
    }
}

bool same_path(fs::path const& first, fs::path const& second) { return _wcsicmp(first.c_str(), second.c_str()) == 0; }

bool uses_path(fs::path const& path, ContentRelocation const& paths) {
    using project::native_files::relative_to;
    return relative_to(path, paths.source) || relative_to(path, paths.destination);
}

bool uses_moved_item(AssetRecord const& record, ContentRelocation const& paths, std::optional<ContentRelocation> const& folders) {
    return (folders && uses_path(record.folder, *folders)) || (record.import_provenance && uses_path(record.source, paths));
}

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
    if (before == nullptr || after == nullptr || before->kind() != assets::AssetKind::Scene || after->kind() != assets::AssetKind::Scene) {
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
    // saving a dependent Scene that can retain overrides for removed members.
    auto first = native_graph_json::encode(before->get<assets::SceneAsset>()->graph);
    auto second = native_graph_json::encode(after->get<assets::SceneAsset>()->graph);
    first.erase("next_entity_id");
    second.erase("next_entity_id");
    return first != second || native_graph_json::encode_scene_settings(before->get<assets::SceneAsset>()->graph) !=
                                  native_graph_json::encode_scene_settings(after->get<assets::SceneAsset>()->graph);
}

bool asset_render_inputs_changed(AssetRecord const* before, AssetRecord const* after) {
    if (!before || !after) {
        return before != after;
    }
    if (before->shares_payload(*after)) {
        return false;
    }
    auto const* first = before->get<assets::SceneAsset>();
    auto const* second = after->get<assets::SceneAsset>();
    return first == nullptr || second == nullptr || !same_render_inputs(first->graph, second->graph);
}

std::optional<AssetRecord> copy_record(AssetRecord const* record) { return record ? std::optional(*record) : std::nullopt; }

template <typename Replacement> AssetCatalog replace_records(AssetCatalog const& base, AssetIds const& ids, Replacement replacement) {
    if (ids.empty()) {
        return base;
    }
    std::vector<AssetRecord> edits;
    std::vector<AssetId>     removed;
    for (auto id : ids) {
        if (auto const* next = replacement(id))
            edits.push_back(*next);
        else if (base->find(id))
            removed.push_back(id);
    }
    // Keep the relative order of newly appended records deterministic.
    std::ranges::sort(edits, {}, &AssetRecord::id);
    return std::make_shared<AssetDatabase const>(base->with_changes(edits, removed));
}

// Only a live target in the draft creates a new persistence requirement. Overrides
// on deleted members remain dormant, protected by the source allocator watermark.
bool has_occurrence(AssetDatabase const& catalog, std::span<SceneEntityKey const> path) {
    for (std::size_t i = 0; i < path.size(); ++i) {
        auto const* record = catalog.find(path[i].composition);
        auto const* scene = record ? record->get<assets::SceneAsset>() : nullptr;
        if (!scene || !scene->graph.index(path[i].entity))
            return false;
        if (i + 1 < path.size()) {
            auto const* link = scene->graph.try_get<LinkedSceneInstance>(path[i].entity);
            if (!link || link->source != path[i + 1].composition)
                return false;
        }
    }
    return true;
}

template <class F> void visit_scene_paths(EntityWorld const& graph, F&& visit) {
    graph.each<LinkedSceneInstance>([&](EntityId, auto const& link) {
        for (auto const& entry : link.overrides)
            visit(entry.path);
    });
    for (auto const& binding : graph.bindings) {
        visit(binding.owner.path);
        visit(binding.target.path);
    }
}

void validate_save_targets(AssetIds const& selected, AssetDatabase const& draft, AssetDatabase const& prospective,
                           AssetDatabase const& saved) {
    std::vector<AssetId> changed_links;
    for (auto id : selected) {
        auto const* record = prospective.find(id);
        if (!record || record->kind() != assets::AssetKind::Scene)
            continue;
        auto const& graph = record->get<assets::SceneAsset>()->graph;
        bool        check_components = !graph.bindings.empty();
        visit_scene_paths(graph, [&](auto const& path) {
            if (!has_occurrence(draft, path))
                return;
            if (!has_occurrence(prospective, path))
                throw std::invalid_argument("Save the linked source Scene first or save the dependent Scenes together.");
            // An existing member can acquire a component in an unsaved source.
            // Only project property overrides if a source on their path differs.
            if (!check_components)
                check_components = std::ranges::any_of(path, [&](auto const& key) {
                    return !draft.find(key.composition)->shares_payload(*prospective.find(key.composition));
                });
        });
        if (check_components && loses_scene_edit_targets(graph, draft, prospective))
            throw std::invalid_argument("Save the linked source's component changes together with its placement edits.");
        if (auto const* old = saved.find(id)) {
            auto const& before = old->get<assets::SceneAsset>()->graph;
            if (std::ranges::any_of(before.entities(), [&](EntityId entity) {
                    return graph.contains(entity) && graph.has<LinkedSceneInstance>(entity) != before.has<LinkedSceneInstance>(entity);
                }))
                changed_links.push_back(id);
        }
    }
    // Saving Detach (or its Undo) alone must not strand the old paths in an
    // unopened containing Scene. Ordinary source deletions can remain dormant.
    AssetIds visited(changed_links.begin(), changed_links.end());
    for (std::size_t i = 0; i < changed_links.size(); ++i) {
        for (auto id : saved.references_to(changed_links[i])) {
            if (!visited.insert(id).second)
                continue;
            auto const* record = saved.find(id);
            if (!record || record->kind() != assets::AssetKind::Scene)
                continue;
            changed_links.push_back(id);
            if (selected.contains(id))
                continue;
            auto const& graph = record->get<assets::SceneAsset>()->graph;
            visit_scene_paths(graph, [&](auto const& path) {
                if (has_occurrence(saved, path) && !has_occurrence(prospective, path))
                    throw std::invalid_argument("Save the detached Scene and its containing Scenes together.");
            });
            if (graph.active_camera >= first_inherited_entity_id || graph.active_environment >= first_inherited_entity_id) {
                auto const resolved = resolve_scene_instances(graph, prospective);
                for (auto active : {graph.active_camera, graph.active_environment}) {
                    if (active >= first_inherited_entity_id && !resolved.graph.contains(active))
                        throw std::invalid_argument("Save the detached Scene with the containing Scene's camera or environment selection.");
                }
            }
        }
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

    void scene_references(SceneDocument const& document) {
        for (auto const& instance : document.foliage) {
            require(instance.mesh);
        }
        scene_references(static_cast<EntityWorld const&>(document));
    }

    void scene_references(EntityWorld const& document) {
        for (auto const dependency : graph_asset_references(document)) {
            require(dependency);
        }
        for (auto const& slot : graph_references(document).mesh_slots) {
            require_slot(slot.mesh, slot.slot);
        }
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
            if (auto const* composition = record->get<assets::SceneAsset>()) {
                scene_references(composition->graph);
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
            auto const& binding = material.textures[index];
            if (binding.metallic_roughness) {
                for (auto const id : {binding.texture, binding.metallic_roughness->metallic_texture}) {
                    if (id && changed(saved_.find(id), draft_.find(id)))
                        include(id);
                }
                continue;
            }
            auto const  id = binding.texture;
            auto const* record = saved_.find(id);
            if (record != nullptr && changed(record, draft_.find(id)) && record->kind() == assets::AssetKind::Texture2D &&
                assets::requires_linear_slot(record->texture_compression())) {
                include(id);
            }
        }
    }

    AssetDatabase const& saved_;
    AssetDatabase const& draft_;
    AssetIds             selected_;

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
    save_position_.reset();
    save_base_.reset();
    save_successor_.reset();
    frozen_detaches_.clear();
    project_ = std::move(project);
    startup_ = {project_ ? project_->descriptor().startup_scene : AssetId{}, {}};
    database_ = saved_database_ = std::move(database);
    settings_ = std::move(settings_version);
    saved_settings_ = std::move(settings);
    asset_revisions_ = std::move(revisions);
    scene_entity_ids_.clear();
    asset_dirty_cache_.clear();
    destinations_.clear();
    scene_views_.clear();
    undo_.clear();
    redo_.clear();
    action_cursors_ = {};
    action_revisions_.clear();
    unsaved_actions_.reset();
    next_version_ = 1;
}

ProjectAuthoringSession ProjectAuthoringSession::stage_import() const {
    ProjectAuthoringSession next;
    next.database_ = next.saved_database_ = database_;
    next.scene_entity_ids_ = scene_entity_ids_;
    return next;
}

void ProjectAuthoringSession::accept_import(ProjectAuthoringSession staged) {
    if (staged.undo_.empty()) {
        return;
    }
    if (staged.saved_database_ != database_) {
        // Validate the entire group before touching live history. The same
        // partially filled catalog page can contain unrelated authored edits.
        auto rebased = stage_import();
        for (auto& transaction : staged.undo_) {
            for (auto const& edit : transaction.assets) {
                auto const* old = edit.before ? &*edit.before : nullptr;
                auto const* current = rebased.database_->find(edit.id);
                if (changed(old, current) || (current && current->revision != old->revision)) {
                    throw std::runtime_error("An import target changed. Retry the import.");
                }
            }
            transaction.actions.clear();
            rebased.perform(std::move(transaction), {});
        }
        staged = std::move(rebased);
    }
    // Validation already ran on these exact versions. Rebind the worker's
    // independent action numbers to the live undo branches in source order.
    auto const first = undo_.size();
    auto const start = action_revisions_.size();
    try {
        for (auto& transaction : staged.undo_) {
            transaction.id = allocate_version();
            auto keys = std::move(transaction.actions);
            transaction.actions.clear();
            for (auto const& key : keys) {
                track_action(transaction, key.key, transaction.id);
            }
            undo_.push_back(std::move(transaction));
            for (auto const& key : undo_.back().actions) {
                action_cursors_[static_cast<unsigned>(key.key.kind)].at(key.key.id).current = key.after;
                asset_dirty_cache_.erase(key.key.id);
            }
        }
    } catch (...) {
        while (undo_.size() > first) {
            for (auto const& key : undo_.back().actions) {
                action_cursors_[static_cast<unsigned>(key.key.kind)].at(key.key.id).current = key.before;
            }
            undo_.pop_back();
        }
        action_revisions_.resize(start);
        throw;
    }
    while (undo_.size() > history_limit) {
        undo_.pop_front();
    }
    redo_.clear();
    unsaved_actions_.reset();
    database_ = std::move(staged.database_);
    scene_entity_ids_ = std::move(staged.scene_entity_ids_);
}

ProjectAuthoringSession::SaveDraft ProjectAuthoringSession::freeze_save(SaveTicket predecessor) const {
    if (!project_) {
        throw std::logic_error("A background save requires an open project.");
    }
    SaveDraft draft;
    if (!save_position_) {
        save_position_ = std::make_shared<SavePoint>();
    }
    draft.predecessor = predecessor ? std::move(predecessor) : save_position_;
    draft.successor = std::make_shared<SavePoint>();
    draft.database = database_;
    draft.settings = settings_;
    draft.startup = startup_;
    draft.scene_ids = scene_entity_ids_;
    draft.destinations = destinations_;
    draft.cursors = action_cursors_;
    return draft;
}

ProjectAuthoringSession ProjectAuthoringSession::stage_save(SaveDraft draft) const {
    if (!project_ || !draft.predecessor || draft.predecessor != save_position_) {
        throw std::logic_error("The queued save no longer follows the expected commit. Review the draft and save again.");
    }
    ProjectAuthoringSession next;
    next.save_base_ = std::move(draft.predecessor);
    next.save_successor_ = std::move(draft.successor);
    next.project_ = std::make_unique<NativeProject>(*project_);
    next.saved_database_ = saved_database_;
    next.asset_revisions_ = asset_revisions_;
    next.saved_settings_ = saved_settings_;
    next.database_ = std::move(draft.database);
    next.scene_entity_ids_ = std::move(draft.scene_ids);
    next.destinations_ = std::move(draft.destinations);
    // A preceding save may have deleted a Scene after this Undo was frozen.
    // Its last registered path belongs to the durable baseline.
    for (auto const& [id, path] : destinations_)
        if (asset_revisions_.contains(id) && !saved_database_->find(id))
            next.destinations_.try_emplace(id, path);
    next.settings_ = std::move(draft.settings);
    next.startup_ = std::move(draft.startup);
    // The writer has no history. Compare the frozen edits to the latest
    // accepted receipt, including saves that completed after freeze_save.
    next.frozen_detaches_ = pending_detaches(draft.cursors);
    next.action_cursors_ = std::move(draft.cursors);
    return next;
}

void ProjectAuthoringSession::accept_save(ProjectAuthoringSession saved, SessionChange const& receipt) {
    if (!project_ || !saved.project_ || !saved.save_base_ || saved.save_base_ != save_position_) {
        throw std::logic_error("The save no longer matches the open session and its saved revisions.");
    }
    save_position_ = std::move(saved.save_successor_);
    // Only the saved baseline advances. Current records and cursors can have
    // moved through edits, undo or redo while the journal was being written.
    *project_ = std::move(*saved.project_);
    saved_database_ = std::move(saved.saved_database_);
    saved_settings_ = std::move(saved.saved_settings_);
    asset_revisions_ = std::move(saved.asset_revisions_);
    for (auto const& key : receipt.documents) {
        auto const  index = static_cast<unsigned>(key.kind);
        auto const& cursors = saved.action_cursors_[index];
        auto const  it = cursors.find(key.id);
        if (auto current = action_cursors_[index].find(key.id); current != action_cursors_[index].end()) {
            current->second.saved = it == cursors.end() ? 0 : it->second.saved;
        }
        if (key.kind == DocumentKind::Scene && !saved_database_->find(key.id)) {
            if (auto path = saved.destinations_.extract(key.id); path)
                destinations_.insert(std::move(path));
        } else {
            destinations_.erase(key.id);
        }
    }
    asset_dirty_cache_.clear();
    unsaved_actions_.reset();
}

AssetId ProjectAuthoringSession::publish_new_project(fs::path const& path, std::string name, AssetId startup) {
    if (project_) {
        throw std::invalid_argument("A project is already open.");
    }
    if (!startup) {
        for (auto const& record : database_->records()) {
            if (record.kind() == assets::AssetKind::Scene) {
                startup = record.id;
                break;
            }
        }
    }
    auto catalog = database_;
    if (!startup) {
        auto initial = std::make_shared<AssetDatabase>(*database_);
        startup = initial->create_with_id(assets::new_asset_id(), "Main", assets::SceneAsset{}, L"Scenes");
        catalog = std::move(initial);
    }
    auto project = NativeProject::create(path, std::move(name), *catalog, startup, {}, settings());
    asset_revisions_ = project_asset_revisions(*project);
    project_ = std::move(project);
    saved_database_ = database_ = std::move(catalog);
    destinations_.clear();
    asset_dirty_cache_.clear();
    saved_settings_ = settings();
    startup_ = {startup, {}};
    for (auto& group : action_cursors_) {
        for (auto& [_, cursor] : group)
            cursor.saved = cursor.current;
    }
    unsaved_actions_.reset();
    return startup;
}

SessionScene const* ProjectAuthoringSession::find_scene(AssetId id) const {
    auto const* record = database_->find(id);
    if (!record || record->kind() != assets::AssetKind::Scene) {
        return nullptr;
    }
    auto&       view = scene_views_[id];
    auto const& graph = record->get<assets::SceneAsset>()->graph;
    if (view.document.get() != &graph || view.name != record->name) {
        view.id = id;
        view.name = record->name;
        view.document = std::shared_ptr<SceneDocument const>(record->payload_data(), &graph);
    }
    view.path.clear();
    if (project_) {
        auto const& store = project_->asset_store();
        if (auto it = destinations_.find(id); it != destinations_.end())
            view.path = it->second;
        else if (auto const* entry = store.find(id))
            view.path = entry->path;
        else
            view.path = store.asset_folder_path(record->folder) / assets::native_asset_filename(record->name, record->kind());
    }
    return &view;
}

bool ProjectAuthoringSession::is_scene(AssetId id) const {
    auto const* record = database_->find(id);
    auto const* saved = saved_database_->find(id);
    return (record && record->kind() == assets::AssetKind::Scene) || (saved && saved->kind() == assets::AssetKind::Scene);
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

AssetId ProjectAuthoringSession::add_scene(SceneDocument document, std::string name, fs::path path, AssetId id, bool pristine) {
    if (document.scene_projection) {
        throw std::invalid_argument("Store linked Scene edits before adding a Scene draft.");
    }
    fs::path folder = L"Scenes";
    if (!path.empty()) {
        auto& store = require_project().asset_store();
        path = store.checked_project_path(path);
        if (!is_native_scene(path))
            throw std::invalid_argument("Choose a .tscene destination.");
        folder = store.asset_folder(path.parent_path());
        if (std::ranges::any_of(destinations_,
                                [&](auto const& item) { return database_->find(item.first) && same_path(item.second, path); }) ||
            std::ranges::any_of(store.entries(), [&](auto const& entry) { return same_path(entry.path, path); }))
            throw std::invalid_argument("A Scene already uses that path.");
    }
    auto catalog = std::make_shared<AssetDatabase>(*database_);
    id = catalog->create_with_id(id ? id : assets::new_asset_id(), std::move(name), assets::SceneAsset{std::move(document)}, folder);
    if (pristine) {
        if (project_)
            throw std::invalid_argument("Only an initial in-memory Scene can be pristine.");
        validate_authored_scene(catalog->find(id)->get<assets::SceneAsset>()->graph, *catalog);
        saved_database_ = replace_records(saved_database_, AssetIds{id}, [&](AssetId) { return catalog->find(id); });
        database_ = std::move(catalog);
        asset_dirty_cache_.clear();
    } else
        commit({.database = std::move(catalog)});
    if (!path.empty())
        destinations_.insert_or_assign(id, std::move(path));
    return id;
}

AssetId ProjectAuthoringSession::open_scene(fs::path const& path) {
    auto&      store = require_project().asset_store();
    auto const checked = store.checked_project_path(path);
    for (auto const& entry : store.entries()) {
        if (entry.metadata.kind == assets::AssetKind::Scene && same_path(entry.path, checked) && find_scene(entry.metadata.id))
            return entry.metadata.id;
    }
    throw std::invalid_argument("The requested Scene is missing from the project catalog: " + path.string());
}

SessionChange ProjectAuthoringSession::refresh() {
    auto&                   project = require_project();
    ProjectAuthoringSession next;
    SessionChange           change;
    // The catalog snapshot retains all objects used during validation.
    auto catalog = std::make_shared<AssetDatabase>();
    auto current = std::make_unique<NativeProject>(project.path(), catalog.get());
    if (current->descriptor().id != project.descriptor().id) {
        throw std::runtime_error("The project identity changed on disk. Reopen the project.");
    }
    for (auto const id : project.changed_assets(*current)) {
        auto const* entry = current->asset_store().find(id);
        change.documents.push_back(
            {(entry && entry->metadata.kind == assets::AssetKind::Scene) || is_scene(id) ? DocumentKind::Scene : DocumentKind::Asset, id});
    }
    if (!project.same_descriptor(*current) || project.folders() != current->folders()) {
        change.documents.push_back(*settings_document());
    }
    if (change.documents.empty()) {
        return change;
    }
    if (dirty()) {
        throw std::runtime_error("The project changed on disk. Save or discard your drafts before refreshing.");
    }
    next.reset(std::move(current), std::move(catalog));
    change.render_inputs = change.documents;
    *this = std::move(next);
    return change;
}

std::vector<AssetId> ProjectAuthoringSession::dirty_assets() const {
    std::vector<AssetId> ids;
    if (database_ == saved_database_) {
        return ids;
    }
    for (auto id : database_->change_candidates(*saved_database_)) {
        if (asset_dirty(id))
            ids.push_back(id);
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
           std::ranges::any_of(database_->change_candidates(*saved_database_), [&](auto id) { return asset_dirty(id); });
}

bool ProjectAuthoringSession::dirty(DocumentKey key) const {
    if (key.kind == DocumentKind::ProjectSettings)
        return settings_document() == key && settings_dirty();
    return asset_dirty(key.id);
}

bool ProjectAuthoringSession::settings_dirty() const {
    return *settings_ != saved_settings_ || (project_ && startup_.scene != project_->descriptor().startup_scene) ||
           std::ranges::any_of(startup_.deletions, [&](AssetId id) { return saved_database_->find(id) && !database_->find(id); });
}

bool ProjectAuthoringSession::dirty() const { return settings_dirty() || assets_dirty(); }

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
            visit_action_path(action_revisions_, cursor.current, cursor.saved,
                              [&](auto const& revision) { actions.insert(revision.action); });
        }
    }
    unsaved_actions_ = actions.size();
    return *unsaved_actions_;
}

void ProjectAuthoringSession::track_action(Transaction& transaction, DocumentKey key, std::uint64_t action) {
    auto& cursor = action_cursors_[static_cast<unsigned>(key.kind)][key.id];
    action_revisions_.push_back({action, cursor.current, transaction.detach});
    transaction.actions.push_back({key, cursor.current, action_revisions_.size()});
}

ProjectAuthoringSession::DetachParticipants ProjectAuthoringSession::pending_detaches(ActionCursors const& cursors) const {
    DetachParticipants participants;
    constexpr auto     scenes = static_cast<unsigned>(DocumentKind::Scene);
    for (auto const& [id, cursor] : cursors[scenes]) {
        auto const saved = action_cursors_[scenes].at(id).saved;
        visit_action_path(action_revisions_, cursor.current, saved, [&](auto const& revision) {
            if (revision.detach)
                participants.emplace_back(revision.action, id);
        });
    }
    return participants;
}

SessionChange ProjectAuthoringSession::detach_scene(AssetId scene, EntityId instance) {
    return commit_edit({.additional_scenes = detach_scene_instance(*database_, scene, instance), .label = "Detach Scene instance"}, true);
}

SessionChange ProjectAuthoringSession::commit(SessionEdit edit) { return commit_edit(std::move(edit), false); }

SessionChange ProjectAuthoringSession::commit_edit(SessionEdit edit, bool detach) {
    Transaction transaction;
    transaction.label = std::move(edit.label);
    transaction.inline_host = edit.inline_host;
    transaction.detach = detach && edit.additional_scenes.size() > 1;
    AssetIds                       staged;
    std::shared_ptr<AssetDatabase> catalog;
    auto const                     stage_scene = [&](AssetId id, SceneDocument document) {
        if (document.scene_projection) {
            throw std::invalid_argument("Store linked Scene edits before committing a Scene draft.");
        }
        if (!staged.insert(id).second)
            throw std::invalid_argument("A transaction may stage a Scene only once.");
        if (!catalog)
            catalog = std::make_shared<AssetDatabase>(edit.database ? *edit.database : *database_);
        auto const* record = catalog->find(id);
        if (!record || record->kind() != assets::AssetKind::Scene)
            throw std::invalid_argument("Scene is unavailable.");
        catalog->replace(id, assets::SceneAsset{std::move(document)});
        edit.database = catalog;
    };
    if (edit.document) {
        stage_scene(edit.scene, std::move(*edit.document));
    }
    for (auto& [id, document] : edit.additional_scenes) {
        stage_scene(id, std::move(document));
    }
    if (edit.database && edit.database != database_) {
        for (auto id : edit.database->change_candidates(*database_)) {
            auto const* old = database_->find(id);
            auto const* next = edit.database->find(id);
            if (changed(old, next))
                transaction.assets.push_back({id, copy_record(old), copy_record(next)});
        }
        if (transaction.assets.empty())
            edit.database.reset();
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

ProjectAuthoringSession::StartupChoice ProjectAuthoringSession::validate_edit(Transaction const& transaction, AssetDatabase const& database,
                                                                              bool forward) const {
    auto const& choice = forward ? transaction.startup_after : transaction.startup_before;
    auto        startup = choice.value_or(startup_);
    if (forward && transaction.discard && transaction.settings_before)
        startup = {project_->descriptor().startup_scene, {}};
    // A settings-only session may never load the catalog. Reject removing
    // the selected Scene or targeting a deleted one through scoped history.
    bool const retargeted = startup.scene != startup_.scene;
    if (startup.scene && !database.find(startup.scene) &&
        (database_->find(startup.scene) || (retargeted && asset_revisions_.contains(startup.scene))))
        throw std::invalid_argument("Restore the startup Scene or change Project Settings first.");
    // Follow reverse edges from changed inputs. Unrelated manifests remain deferred.
    std::vector<AssetId> affected;
    AssetIds             seen;
    auto                 add = [&](AssetId id) {
        if (seen.insert(id).second)
            affected.push_back(id);
    };
    for (auto const& edit : transaction.assets) {
        auto const* previous = database_->find(edit.id);
        auto const* next = database.find(edit.id);
        if (previous && next && previous->kind() != next->kind())
            throw std::invalid_argument("An existing asset cannot change type.");
        if (previous && (!next || asset_edit_affects_graph_validation(*previous, *next)))
            add(edit.id);
    }
    for (std::size_t i = 0; i < affected.size(); ++i) {
        for (auto parent : database.references_to(affected[i]))
            add(parent);
    }
    for (auto const& edit : transaction.assets) {
        auto const* previous = database_->find(edit.id);
        auto const* next = database.find(edit.id);
        if (!previous || !next || !previous->shares_payload(*next))
            add(edit.id);
    }
    database.validate_changes(affected);
    for (auto id : affected) {
        auto const* record = database.find(id);
        if (!record || record->kind() != assets::AssetKind::Scene)
            continue;
        try {
            validate_authored_scene(record->get<assets::SceneAsset>()->graph, database, SceneValidation::Edit);
        } catch (std::invalid_argument const& error) {
            throw std::invalid_argument(std::format("Scene '{}': {}", record->name, error.what()));
        }
    }
    return startup;
}

SessionChange ProjectAuthoringSession::perform(Transaction transaction, AssetCatalog database) {
    if (transaction.assets.empty() && !transaction.settings_before && !transaction.relocation) {
        return {};
    }
    auto const first_revision = action_revisions_.size();
    try {
        transaction.id = allocate_version();
        for (auto const& asset : transaction.assets) {
            auto const kind = (asset.before && asset.before->kind() == assets::AssetKind::Scene) ||
                                      (asset.after && asset.after->kind() == assets::AssetKind::Scene)
                                  ? DocumentKind::Scene
                                  : DocumentKind::Asset;
            track_action(transaction, {kind, asset.id}, transaction.id);
        }
        if (transaction.settings_before && project_) {
            track_action(transaction, {DocumentKind::ProjectSettings, project_->descriptor().id}, transaction.id);
        }
        undo_.push_back(std::move(transaction));
    } catch (...) {
        action_revisions_.resize(first_revision);
        throw;
    }
    try {
        auto& pending = undo_.back();
        auto  change = pending.relocation ? apply_relocation(pending, true, true) : apply(pending, true, std::move(database));
        if (undo_.size() > history_limit) {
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
    std::optional<decltype(scene_entity_ids_)> scene_ids;
    if (!transaction.assets.empty()) {
        // Source IDs name inherited members in other documents. Rewinding history
        // must not let a later edit allocate an identity retained by an override.
        scene_ids = scene_entity_ids_;
        AssetIds                                              corrected;
        std::unordered_map<AssetId, AssetRecord, AssetIdHash> replacements;
        for (auto const& edit : transaction.assets) {
            auto const* previous = database_->find(edit.id);
            auto const* next = database->find(edit.id);
            auto const* first = previous ? previous->get<assets::SceneAsset>() : nullptr;
            auto const* second = next ? next->get<assets::SceneAsset>() : nullptr;
            if (first == nullptr && second == nullptr) {
                continue;
            }
            auto& high_water = (*scene_ids)[edit.id];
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
    SessionChange result;
    auto          next_startup = validate_edit(transaction, *database, forward);
    result.catalog_changed = next_startup.scene != startup_.scene;
    for (auto const& edit : transaction.assets) {
        auto const        kind = (edit.before && edit.before->kind() == assets::AssetKind::Scene) ||
                                         (edit.after && edit.after->kind() == assets::AssetKind::Scene)
                                     ? DocumentKind::Scene
                                     : DocumentKind::Asset;
        DocumentKey const key{kind, edit.id};
        result.documents.push_back(key);
        auto const* old = database_->find(edit.id);
        auto const* next = database->find(edit.id);
        result.catalog_changed |= !old || !next || old->name != next->name || old->folder != next->folder;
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
        if (*next_settings != *settings_ || transaction.startup_before) {
            auto const key = settings_document().value();
            result.documents.push_back(key);
            if (next_settings->values != settings_->values) {
                result.render_inputs.push_back(key);
            }
        }
    }
    for (auto const& edit : transaction.assets)
        asset_dirty_cache_.erase(edit.id);
    database_ = std::move(database);
    if (scene_ids) {
        scene_entity_ids_.swap(*scene_ids);
    }
    settings_ = std::move(next_settings);
    startup_ = std::move(next_startup);
    for (auto const& action : transaction.actions) {
        auto& cursor = action_cursors_[static_cast<unsigned>(action.key.kind)].at(action.key.id);
        cursor.current = forward ? (transaction.discard ? cursor.saved : action.after) : action.before;
    }
    unsaved_actions_.reset();
    return result;
}

bool ProjectAuthoringSession::Transaction::matches(std::optional<DocumentKey> target) const {
    return !target || inline_host == target || std::ranges::contains(actions, *target, &ActionChange::key);
}

bool ProjectAuthoringSession::Transaction::uses_paths_of(Relocation const& move) const {
    // An empty folder or loose file doesn't have an asset ID. A later
    // creation can also depend on a folder without sharing a participant.
    if (relocation) {
        return uses_path(relocation->paths.source, move.paths) || uses_path(relocation->paths.destination, move.paths);
    }
    auto const uses = [&](std::optional<AssetRecord> const& record) {
        return record && uses_moved_item(*record, move.paths, move.folders);
    };
    return std::ranges::any_of(assets, [&](AssetChange const& change) { return uses(change.before) || uses(change.after); });
}

std::string ProjectAuthoringSession::Transaction::title() const {
    if (relocation) {
        auto const& [from, to] = relocation->paths;
        auto const* verb = from.parent_path() == to.parent_path() ? "Rename" : "Move";
        auto const* kind = relocation->scene ? "Scene" : relocation->folders ? "folder" : "file";
        return std::format("{} {} · {}", verb, kind, project::native_files::path_text(to.filename()));
    }
    if (!label.empty()) {
        return label;
    }
    if (discard) {
        return "Discard changes";
    }
    if (assets.empty()) {
        if (startup_after) {
            return startup_after->scene ? "Set startup Scene" : "Clear startup Scene";
        }
        return "Edit Project Settings";
    }
    if (assets.size() != 1) {
        return std::format("Edit {} documents", actions.size());
    }
    auto const& edit = assets.front();
    auto const& record = edit.after ? *edit.after : *edit.before;
    auto const* verb = !edit.before                                ? "Create"
                       : !edit.after                               ? "Delete"
                       : edit.before->name != edit.after->name     ? "Rename"
                       : edit.before->folder != edit.after->folder ? "Move"
                                                                   : "Edit";
    return std::format("{} {} · {}", verb, assets::asset_kind_name(record.kind()), record.name);
}

HistoryPreview ProjectAuthoringSession::describe(Transaction const& transaction, std::size_t document_limit) const {
    HistoryPreview preview;
    preview.action = transaction.id;
    preview.label = transaction.title();
    preview.document_count = transaction.actions.size();
    preview.documents.reserve(std::min(document_limit, preview.document_count));
    if (transaction.relocation) {
        auto const& move = *transaction.relocation;
        auto const& [from, to] = move.paths;
        preview.writes_project = true;
        auto const& root = project_->path().parent_path();
        preview.detail = std::format("{} → {}", project::native_files::path_text(from.lexically_relative(root)),
                                     project::native_files::path_text(to.lexically_relative(root)));
        for (auto const& action : transaction.actions) {
            if (preview.documents.size() == document_limit) {
                break;
            }
            auto const* record = database_->find(action.key.id);
            if (!record) {
                record = saved_database_->find(action.key.id);
            }
            preview.documents.push_back(record ? record->name : assets::asset_id_string(action.key.id));
        }
        return preview;
    }

    for (auto const& edit : transaction.assets) {
        if (preview.documents.size() == document_limit) {
            break;
        }
        auto const* record = edit.after ? &*edit.after : edit.before ? &*edit.before : saved_database_->find(edit.id);
        preview.documents.push_back(record ? record->name : assets::asset_id_string(edit.id));
    }
    if (transaction.settings_before && preview.documents.size() < document_limit) {
        preview.documents.emplace_back("Project Settings");
    }
    return preview;
}

AssetRecord const* ProjectAuthoringSession::pending_deletion(Transaction const& transaction) const {
    if (!transaction.relocation || transaction.relocation->scene || database_ == saved_database_) {
        return nullptr;
    }
    // Undoing a later creation can remove the draft before its saved
    // entry disappears. Never carry that entry along with a folder move.
    auto const& move = *transaction.relocation;
    for (auto const& group : action_cursors_) {
        for (auto const& [id, cursor] : group) {
            if (cursor.current == cursor.saved || database_->find(id)) {
                continue;
            }
            auto const* saved = saved_database_->find(id);
            if (saved && uses_moved_item(*saved, move.paths, move.folders) &&
                !std::ranges::contains(transaction.actions, id, [](ActionChange const& action) { return action.key.id; })) {
                return saved;
            }
        }
    }
    return nullptr;
}

std::deque<ProjectAuthoringSession::Transaction>::const_reverse_iterator
ProjectAuthoringSession::find_restore(HistoryDirection direction, std::optional<DocumentKey> target, HistoryPreview* preview,
                                      std::size_t document_limit) const {
    bool const  forward = direction == HistoryDirection::Redo;
    auto const& history = forward ? redo_ : undo_;
    auto        found =
        std::ranges::find_if(history | std::views::reverse, [&](Transaction const& transaction) { return transaction.matches(target); });
    if (found == history.rend()) {
        return found;
    }
    if (preview) {
        *preview = describe(*found, document_limit);
    }
    if (auto const* deleted = pending_deletion(*found)) {
        if (preview) {
            preview->conflict = std::format("Save the deletion of '{}' before moving this item.", deleted->name);
        }
        return history.rend();
    }
    if (found == history.rbegin() && !found->reordered && !found->discard) {
        return found;
    }
    // Compare writes, not saved cursors. Discard can return to an earlier
    // saved cursor while remaining a distinct, undoable action.
    if (std::any_of(history.rbegin(), found, [&](Transaction const& skipped) {
            return std::ranges::any_of(skipped.actions, [&](ActionChange const& action) {
                return std::ranges::contains(found->actions, action.key, &ActionChange::key);
            });
        })) {
        if (preview) {
            preview->conflict = "Another action must be restored first because it changes the same document.";
        }
        return history.rend();
    }
    if (std::any_of(history.rbegin(), found, [&](Transaction const& skipped) {
            return (found->relocation && skipped.uses_paths_of(*found->relocation)) ||
                   (skipped.relocation && found->uses_paths_of(*skipped.relocation));
        })) {
        if (preview) {
            preview->conflict = "Restore the other action using this path first.";
        }
        return history.rend();
    }
    if (found->relocation) {
        // A path change rechecks the affected documents and the actual
        // destination immediately before its durable write.
        return found;
    }
    // Skipped edits may introduce a dependency without touching any of
    // those documents. Check the prospective catalog without publishing it.
    try {
        static_cast<void>(validate_edit(*found, *apply_assets(*found, forward), forward));
    } catch (std::invalid_argument const& error) {
        if (preview) {
            preview->conflict = error.what();
        }
        return history.rend();
    }
    return found;
}

HistoryPreview ProjectAuthoringSession::preview_restore(HistoryDirection direction, std::optional<DocumentKey> target,
                                                        std::size_t document_limit) const {
    HistoryPreview preview;
    find_restore(direction, target, &preview, document_limit);
    return preview;
}

std::vector<HistoryPreview> ProjectAuthoringSession::history(HistoryDirection direction, std::optional<DocumentKey> target) const {
    auto const&                 transactions = direction == HistoryDirection::Redo ? redo_ : undo_;
    std::vector<HistoryPreview> result;
    for (auto const& transaction : transactions | std::views::reverse) {
        if (transaction.matches(target)) {
            result.push_back(result.empty() ? preview_restore(direction, target) : describe(transaction));
        }
    }
    return result;
}

bool ProjectAuthoringSession::can_restore(HistoryDirection direction, std::optional<DocumentKey> target) const {
    auto const& history = direction == HistoryDirection::Redo ? redo_ : undo_;
    return find_restore(direction, target) != history.rend();
}

SessionChange ProjectAuthoringSession::restore(HistoryDirection direction, std::optional<DocumentKey> target) {
    bool const forward = direction == HistoryDirection::Redo;
    auto&      from = forward ? redo_ : undo_;
    auto&      to = forward ? undo_ : redo_;
    auto const found = find_restore(direction, target);
    if (found == from.crend()) {
        return {};
    }
    auto const transaction = from.begin() + std::distance(from.cbegin(), std::prev(found.base()));
    to.emplace_back();
    try {
        auto result = transaction->relocation ? apply_relocation(*transaction, forward, false) : apply(*transaction, forward, {});
        // Even when a skipped action later reaches the top, its original
        // prerequisites may now be on the other side of the history.
        for (auto it = std::next(transaction); it != from.end(); ++it) {
            it->reordered = true;
        }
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
    if (key.kind == DocumentKind::ProjectSettings) {
        transaction.settings_before = settings_;
        transaction.startup_before = startup_;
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
    for (auto const id : dirty_assets()) {
        requested.push_back({DocumentKind::Asset, id});
    }
    if (auto const settings = settings_document(); settings && dirty(*settings)) {
        requested.push_back(*settings);
    }
    return save_documents(requested);
}

ProjectAuthoringSession::FirstSceneSave ProjectAuthoringSession::stage_first_scene_save(DocumentKey key, SessionScene const& view,
                                                                                        fs::path const& target, AssetCatalog& draft) {
    FirstSceneSave result;
    if (view.path == target) {
        return result;
    }
    // First publication usually just binds the draft's destination. If an
    // earlier move owns that location, record the new move separately so
    // the previous paths remain reversible.
    auto const depends_on_path = [&](Transaction const& action) {
        return action.relocation && (action.matches(key) || (action.relocation->folders && uses_path(target, action.relocation->paths)));
    };
    if (std::ranges::any_of(redo_, depends_on_path)) {
        throw std::invalid_argument("Redo the pending move before choosing a different path, or save at the current path.");
    }
    if (std::ranges::any_of(undo_, depends_on_path)) {
        Transaction action;
        action.id = allocate_version();
        action.relocation = Relocation{.paths = {view.path, target}, .scene = key.id, .original_name = view.name, .new_name = view.name};
        action.actions.push_back({key, 0, 0});
        result.move = std::move(action);
    }
    auto const folder = project_->asset_store().asset_folder(target.parent_path());
    if (folder == draft->find(key.id)->folder) {
        return result;
    }
    auto record = *draft->find(key.id);
    record.folder = folder;
    draft = replace_records(draft, AssetIds{key.id}, [&](AssetId) { return &record; });

    // Reserve all folder values before writing. With a recorded move, older
    // edits stay in their original folders. Later edits must follow the new
    // destination when redone.
    auto const bind = [&](auto& history) {
        for (auto& action : history) {
            for (auto& edit : action.assets) {
                if (edit.id != key.id) {
                    continue;
                }
                if (edit.before) {
                    result.folders.emplace_back(&edit.before->folder, folder);
                }
                if (edit.after) {
                    result.folders.emplace_back(&edit.after->folder, folder);
                }
            }
        }
    };
    if (!result.move) {
        bind(undo_);
    }
    bind(redo_);
    return result;
}

SessionChange ProjectAuthoringSession::save_documents(std::span<DocumentKey const> requested, fs::path const& destination) {
    auto&                                     project = require_project();
    std::vector<project::NativeDocumentWrite> documents;
    AssetSavePlan                             plan(*saved_database_, *database_);
    auto                                      destinations = destinations_;
    auto                                      draft = database_;
    FirstSceneSave                            first;
    SessionChange                             result;
    std::optional<ProjectRenderSettings>      next_settings;
    auto const                                previous = project.descriptor().startup_scene;
    auto const                                deleting_startup = previous && !database_->find(previous) && saved_database_->find(previous);
    auto const                                settings_key = settings_document().value();
    bool                                      save_settings = false;
    for (auto const key : requested) {
        if (key.kind == DocumentKind::ProjectSettings) {
            if (settings_key != key || !destination.empty()) {
                throw std::invalid_argument("The project settings document does not match the open project.");
            }
            save_settings = true;
            continue;
        }
        if (!database_->find(key.id) && !saved_database_->find(key.id))
            throw std::invalid_argument("The document does not exist.");
        if (!destination.empty()) {
            auto const* view = find_scene(key.id);
            auto const  target = project.asset_store().checked_project_path(destination);
            if (!view || !is_native_scene(target) || (saved_database_->find(key.id) && !same_path(view->path, target)))
                throw std::invalid_argument("Use Save As or Move to change the destination.");
            if (!saved_database_->find(key.id)) {
                if (std::ranges::any_of(destinations, [&](auto const& item) {
                        return item.first != key.id && database_->find(item.first) && same_path(item.second, target);
                    }))
                    throw std::invalid_argument("Another Scene draft uses this destination.");
                destinations.insert_or_assign(key.id, target);
                first = stage_first_scene_save(key, *view, target, draft);
                if (first.move) {
                    result.relocation = first.move->relocation->paths;
                    result.catalog_changed = true;
                }
            }
        }
        plan.include(key.id);
        save_settings |= deleting_startup && key.id == previous;
    }
    if (save_settings && settings_dirty()) {
        next_settings = settings();
        documents.push_back(project.settings_write(*next_settings, startup_.scene));
        result.documents.push_back(settings_key);
        if (deleting_startup)
            plan.include(previous);
        for (auto id : startup_.deletions)
            if (!database_->find(id))
                plan.include(id);
        // Undo after a durable deletion must resurrect the selected Scene.
        // Other edits to an already durable replacement remain private.
        if (startup_.scene && !saved_database_->find(startup_.scene))
            plan.include(startup_.scene);
    }
    auto const selected = plan.finish();
    // A promoted child can outlive its placement, or the same placement
    // can be linked again. Neither shape reveals which paths Detach rewrote.
    // Keep each still-pending remap together, even after Undo history rolls off.
    auto const validate_detaches = [&](DetachParticipants const& participants) {
        std::unordered_set<std::uint64_t> included;
        for (auto const& [action, id] : participants) {
            if (selected.contains(id))
                included.insert(action);
        }
        for (auto const& [action, id] : participants) {
            if (included.contains(action) && !selected.contains(id) && authored_changes(saved_database_->find(id), draft->find(id)))
                throw std::invalid_argument("Save the detached Scene and its containing Scenes together.");
        }
    };
    if (save_base_)
        validate_detaches(frozen_detaches_);
    else
        validate_detaches(pending_detaches(action_cursors_));
    auto baseline = replace_records(saved_database_, selected, [&](AssetId id) { return draft->find(id); });
    validate_save_targets(selected, *database_, *baseline, *saved_database_);
    // Reserve identities in the persisted source without publishing its unrelated draft.
    AssetIds                                              reservations;
    std::unordered_map<AssetId, AssetRecord, AssetIdHash> advanced;
    std::vector<AssetId>                                  pending(selected.begin(), selected.end());
    AssetIds                                              visited;
    for (std::size_t i = 0; i < pending.size(); ++i) {
        auto id = pending[i];
        if (!visited.insert(id).second)
            continue;
        auto const* record = baseline->find(id);
        if (!record || record->kind() != assets::AssetKind::Scene)
            continue;
        auto deps = record->dependencies();
        pending.insert(pending.end(), deps.begin(), deps.end());
        auto water = scene_entity_ids_.find(id);
        if (selected.contains(id) || water == scene_entity_ids_.end())
            continue;
        auto const& saved = record->get<assets::SceneAsset>()->graph;
        if (water->second <= saved.next_entity_id)
            continue;
        auto scene = saved;
        scene.next_entity_id = water->second;
        auto copy = *record;
        copy.payload = std::make_shared<assets::AssetPayload const>(assets::SceneAsset{std::move(scene)});
        copy.deferred_payload.reset();
        reservations.insert(id);
        advanced.emplace(id, std::move(copy));
    }
    baseline = replace_records(baseline, reservations, [&](AssetId id) { return &advanced.at(id); });
    auto sorted = std::vector<AssetId>(selected.begin(), selected.end());
    std::ranges::sort(sorted);
    for (auto const id : sorted) {
        result.documents.push_back({is_scene(id) ? DocumentKind::Scene : DocumentKind::Asset, id});
        // A Scene's filename can differ from its display name. Remember it
        // before publication removes its catalog entry.
        if (!baseline->find(id) && is_scene(id)) {
            auto const* entry = project.asset_store().find(id);
            if (!entry)
                throw std::invalid_argument("The deleted Scene is missing from the saved catalog.");
            destinations.insert_or_assign(id, entry->path);
        }
    }
    if (result.documents.empty()) {
        return {};
    }

    if (first.move) {
        undo_.push_back(std::move(*first.move));
    }
    try {
        write_project_changes(project, *saved_database_, *baseline, asset_revisions_, documents, destinations);
    } catch (...) {
        if (first.move) {
            undo_.pop_back();
        }
        throw;
    }
    save_position_.reset();
    for (auto& [bound, folder] : first.folders) {
        *bound = std::move(folder);
    }
    if (undo_.size() > history_limit) {
        undo_.pop_front();
    }
    database_ = std::move(draft);
    saved_database_ = std::move(baseline);
    asset_dirty_cache_.clear();
    destinations_.swap(destinations);
    for (auto id : selected)
        if (saved_database_->find(id))
            destinations_.erase(id);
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

AssetId ProjectAuthoringSession::save_scene_as(AssetId id, fs::path const& destination) {
    auto const  path = require_project().asset_store().checked_project_path(destination);
    auto const* scene = find_scene(id);
    if (!scene || !is_native_scene(path))
        throw std::invalid_argument("Save a Scene to a .tscene file.");
    if (!saved_database_->find(id) || same_path(scene->path, path)) {
        save({DocumentKind::Scene, id}, path);
        return id;
    }
    if (fs::exists(path))
        throw std::invalid_argument("Choose an unused Scene destination.");
    auto next = add_scene(*scene->document, path_name(path), path);
    save({DocumentKind::Scene, next});
    return next;
}

AssetId ProjectAuthoringSession::relocate_scene(AssetId id, fs::path const& destination, std::optional<std::string> name, bool duplicate) {
    auto&       project = require_project();
    auto const  path = project.asset_store().checked_project_path(destination);
    auto const* existing = project.asset_store().find(id);
    if (!existing || !is_scene(id) || !is_native_scene(path))
        throw std::invalid_argument("Choose a saved Scene and a .tscene destination.");
    if (fs::exists(path) && (duplicate || !same_path(existing->path, path)))
        throw std::invalid_argument("Choose an unused Scene destination.");
    if (duplicate) {
        if (dirty({DocumentKind::Scene, id}))
            throw std::invalid_argument("Save the Scene before duplicating it.");
        auto catalog = std::make_shared<AssetDatabase>(*database_);
        auto next = catalog->duplicate(id, name.value_or(path_name(path)));
        catalog->move(next, project.asset_store().asset_folder(path.parent_path()));
        commit({.database = std::move(catalog)});
        save({DocumentKind::Scene, next}, path);
        return next;
    }
    auto const* record = database_->find(id);
    if (!record) {
        throw std::invalid_argument("Restore the deleted Scene before moving it.");
    }
    if (existing->path != path || (name && *name != record->name)) {
        Transaction transaction;
        transaction.relocation = Relocation{
            .paths = {existing->path, path}, .scene = id, .original_name = record->name, .new_name = name.value_or(record->name)};
        perform(std::move(transaction), {});
    }
    return id;
}

void ProjectAuthoringSession::change_startup(Transaction& transaction, AssetId choice, AssetId deleted) {
    auto const& project = require_project();
    if (choice && (choice == deleted || !database_->find(choice) || !is_scene(choice) || !project.asset_store().find(choice)))
        throw std::invalid_argument("Choose a saved Scene as startup.");
    transaction.settings_before = transaction.settings_after = settings_;
    transaction.startup_before = startup_;
    auto next = startup_;
    next.scene = choice;
    std::erase_if(next.deletions, [&](AssetId id) { return !saved_database_->find(id) || database_->find(id); });
    if (deleted)
        next.deletions.push_back(deleted);
    transaction.startup_after = std::move(next);
}

void ProjectAuthoringSession::set_startup_scene(AssetId id) {
    if (id == startup_.scene)
        return;
    Transaction transaction;
    change_startup(transaction, id);
    perform(std::move(transaction), {});
}

void ProjectAuthoringSession::delete_scene(AssetId id, AssetId replacement) {
    auto const* record = database_->find(id);
    if (!record || record->kind() != assets::AssetKind::Scene || !require_project().asset_store().find(id))
        throw std::invalid_argument("Choose a saved Scene to delete.");
    if (dirty({DocumentKind::Scene, id}))
        throw std::invalid_argument("Save or undo the Scene's changes before deleting it.");
    if (!database_->references_to(id).empty())
        throw std::invalid_argument("A Scene draft still links to this Scene.");
    Transaction transaction;
    if (id == startup_.scene)
        change_startup(transaction, replacement, id);
    else if (replacement)
        throw std::invalid_argument("A startup replacement applies only when deleting the startup Scene.");
    transaction.assets.push_back({id, copy_record(record), std::nullopt});
    perform(std::move(transaction), {});
    scene_views_.erase(id);
}

void ProjectAuthoringSession::relocate_content(fs::path const& source, fs::path const& destination) {
    auto&      project = require_project();
    auto const from = project.checked_content_path(source);
    auto const to = project.checked_content_path(destination);
    if (from != to) {
        Transaction transaction;
        transaction.relocation = Relocation{.paths = {from, to}, .identity = project::native_files::file_identity(from)};
        if (project.has_folder(from)) {
            auto const& store = project.asset_store();
            transaction.relocation->folders = ContentRelocation{store.asset_folder(from), store.asset_folder(to)};
        }
        perform(std::move(transaction), {});
    }
}

namespace {
// Apply the same path mapping to the saved records and to the author's
// draft payloads. The native writer validates its own persisted sources.
AssetCatalog stage_content_paths(AssetCatalog const& catalog, assets::NativeAssetStore const& store, ContentRelocation const& paths,
                                 bool folder_move, bool validate_sources, AssetIds& affected) {
    auto const& [from, to] = paths;
    auto const               case_only = project::native_files::same_path(from, to);
    auto const               moved = [&](fs::path const& path) { return project::native_files::path_after_folder_move(path, from, to); };
    std::vector<AssetRecord> replacements;
    for (auto const& record : catalog->records()) {
        if (validate_sources && record.import_provenance) {
            validate_source_move(record.source, *record.import_provenance, from, to);
        }
        auto const folder = store.asset_folder_path(record.folder);
        auto const target = folder_move ? moved(folder) : std::nullopt;
        if (folder_move && !case_only && project::native_files::relative_to(folder, to)) {
            throw std::invalid_argument("A project document already uses the destination folder.");
        }
        auto const source = record.import_provenance ? moved(record.source) : std::nullopt;
        if (!target && !source) {
            continue;
        }
        affected.insert(record.id);
        auto& copy = replacements.emplace_back(record);
        if (target) {
            copy.folder = store.asset_folder(*target);
        }
        if (source) {
            for (auto& input : copy.import_provenance->inputs) {
                if (project::native_files::same_path(input.path, record.source.filename())) {
                    input.path = source->filename();
                }
            }
            copy.source = *source;
            copy.import_provenance->original_source = *source;
        }
    }
    if (replacements.empty()) {
        return catalog;
    }
    return std::make_shared<AssetDatabase const>(catalog->with_changes(replacements, {}));
}
} // namespace

SessionChange ProjectAuthoringSession::apply_relocation(Transaction& transaction, bool forward, bool initial) {
    auto&                   project = require_project();
    auto const&             store = project.asset_store();
    auto const&             move = *transaction.relocation;
    ContentRelocation const paths = forward ? move.paths : ContentRelocation{move.paths.destination, move.paths.source};
    auto const& [from, to] = paths;
    auto const id = move.scene;
    bool const case_only = project::native_files::same_path(from, to);

    // Keep both catalog versions. Publishing a path is independent of
    // publishing a dirty payload, even when both belong to the same Scene.
    AssetIds   affected;
    auto       destinations = destinations_;
    auto const moved = [&](fs::path const& path) { return project::native_files::path_after_folder_move(path, from, to); };
    for (auto& [key, path] : destinations) {
        if (!database_->find(key)) {
            continue;
        }
        if (!case_only && project::native_files::relative_to(path, to)) {
            throw std::invalid_argument("Another draft uses the destination.");
        }
        if (!id || id == key) {
            if (auto next = moved(path)) {
                path = std::move(*next);
                affected.insert(key);
            }
        }
    }

    auto const stage_catalog = [&](AssetCatalog const& catalog) -> AssetCatalog {
        if (!id) {
            return stage_content_paths(catalog, store, paths, move.folders.has_value(), catalog != saved_database_, affected);
        }
        auto const* entry = store.find(id);
        auto const* record = catalog->find(id);
        // Undo of a saved deletion can reinstate a working Scene before
        // it has a catalog entry again. Its registered path is reserved.
        if (!entry && !initial && catalog == saved_database_ && !record) {
            return catalog;
        }
        auto const path = entry ? entry->path : destinations_.contains(id) ? destinations_.at(id) : fs::path{};
        if (!record || path != from || record->name != (forward ? move.original_name : move.new_name)) {
            throw std::invalid_argument("The Scene no longer matches the recorded path and name.");
        }
        if (!case_only && project::native_files::present(to)) {
            throw std::invalid_argument("Another file uses the Scene destination.");
        }
        auto copy = *record;
        copy.name = forward ? move.new_name : move.original_name;
        copy.folder = store.asset_folder(to.parent_path());
        affected.insert(id);
        return replace_records(catalog, affected, [&](AssetId) { return &copy; });
    };
    auto          draft = stage_catalog(database_);
    auto          baseline = saved_database_ == database_ ? draft : stage_catalog(saved_database_);
    SessionChange result;
    result.catalog_changed = true;
    result.relocation = paths;
    for (auto key : affected) {
        result.documents.push_back({is_scene(key) || destinations.contains(key) ? DocumentKind::Scene : DocumentKind::Asset, key});
    }
    std::ranges::sort(result.documents, {}, &DocumentKey::id);
    if (initial) {
        // Durable path edits participate in scoped history but leave the
        // working and saved action cursors for content edits untouched.
        for (auto key : result.documents) {
            transaction.actions.push_back({key, 0, 0});
        }
    } else if (!std::ranges::equal(transaction.actions, result.documents, {}, &ActionChange::key)) {
        throw std::invalid_argument("The affected documents changed. Restore dependent edits before moving this item.");
    }

    if (id) {
        if (baseline != saved_database_) {
            write_project_changes(project, *saved_database_, *baseline, asset_revisions_, {}, {{id, to}});
        }
    } else {
        // An implicit folder may exist only through newly restored drafts.
        if (initial || affected.empty() || !move.folders || baseline != saved_database_ || project.has_folder(from)) {
            project.relocate_content(from, to, move.identity);
        } else if (project::native_files::file_identity(from) != move.identity) {
            throw std::invalid_argument("The original project item was removed or replaced.");
        }
    }
    save_position_.reset();
    database_ = std::move(draft);
    saved_database_ = std::move(baseline);
    destinations_.swap(destinations);
    asset_dirty_cache_.clear();
    return result;
}
} // namespace tajs::scene
