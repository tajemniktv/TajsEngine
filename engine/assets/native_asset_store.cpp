#include "engine/core/diagnostics/diagnostics.h"
#include "engine/assets/native_asset_store.h"
#include "engine/platform/parallel_files.h"
#include "engine/assets/engine_content.h"

#include "engine/platform/native_file_transaction.h"

#include <windows.h>

#include <algorithm>
#include <exception>
#include <format>
#include <set>
#include <stdexcept>
#include <unordered_set>

namespace tajs::assets {
namespace fs = std::filesystem;
using namespace project::native_files;
namespace {

std::size_t opened_manifest_fingerprint(std::size_t const contents, NativeAssetEntry const& entry) {
    // Losing a dependency changes the availability of an otherwise unchanged document.
    return contents ^ (std::hash<std::wstring_view>{}(entry.path.native()) << 1) ^ AssetIdHash {}(entry.missing_dependency);
}

void resolve_source(NativeAssetEntry& entry, fs::path const& root) {
    auto& metadata = entry.metadata;
    if (!same_path(entry.path.extension(), native_asset_extension(metadata.kind)))
        throw std::invalid_argument("Invalid virtual asset extension.");
    if (!metadata.source.empty() && metadata.source.is_relative())
        metadata.source = (root / metadata.source).lexically_normal();
}
}

NativeAssetStore::NativeAssetStore(fs::path const& database, std::vector<fs::path> const& content_roots,
                                   std::optional<project::ObjectReader> reader, project::CatalogSnapshot snapshot,
                                   AssetDatabase* initial_catalog)
    : reader_(std::move(reader)) {
    auto const project_root = database.parent_path();
    if (project_root.empty()) {
        throw std::invalid_argument("A native asset store needs a project directory.");
    }
    root_ = fs::weakly_canonical(fs::absolute(project_root)).lexically_normal().make_preferred();
    if (!root_.has_filename() && root_ != root_.root_path()) {
        root_ = root_.parent_path();
    }
    for (auto const& requested : content_roots) {
        auto root = project_path(root_, requested, true);
        if (std::ranges::any_of(content_roots_, [&](auto const& other) {
                return relative_to(root, other).has_value() || relative_to(other, root).has_value();
            })) {
            throw std::invalid_argument("Project content roots must not overlap.");
        }
        content_roots_.push_back(std::move(root));
    }
    scan(std::move(snapshot), initial_catalog);
    for (auto const& entry : index_.entries) {
        opened_fingerprints_[entry.metadata.id] = opened_manifest_fingerprint(index_.fingerprints.at(entry.metadata.id), entry);
    }
}

void NativeAssetStore::scan(project::CatalogSnapshot source, AssetDatabase* initial_catalog) {
    Index snapshot;
    auto& entries = snapshot.entries;
    entries.resize(source.rows.size());
    std::vector<AssetRecord> records(initial_catalog ? entries.size() : 0);
    platform::parallel_files(entries.size(), [&](std::size_t i) {
        auto& row = source.rows[i];
        auto& entry = entries[i];
        entry.path = root_ / row.path;
        if (std::ranges::none_of(content_roots_, [&](auto const& mount) { return relative_to(entry.path, mount).has_value(); }))
            throw std::runtime_error("Invalid mounted content path.");
        entry.manifest = std::move(row.manifest);
        entry.metadata = read_asset_summary(row.summary);
        resolve_source(entry, root_);
        if (initial_catalog)
            records[i] = defer_entry(entry);
    });
    snapshot.fingerprints.reserve(entries.size());
    for (size_t i = 0; i < entries.size(); ++i)
        snapshot.fingerprints.emplace(entries[i].metadata.id, source.rows[i].generation);
    snapshot.build();
    if (initial_catalog) {
        std::erase_if(records,
                      [&](auto const& record) { return static_cast<bool>(entries[snapshot.indices.at(record.id)].missing_dependency); });
        *initial_catalog = AssetDatabase::from_records(records);
    }
    for (auto const& path : source.folders) {
        if (std::ranges::none_of(content_roots_, [&](auto const& mount) { return relative_to(path, mount).has_value(); }))
            throw std::runtime_error("Virtual folder is outside a content root.");
    }
    folders_ = std::move(source.folders);
    generation_ = source.generation;
    index_ = std::move(snapshot);
}

void NativeAssetStore::Index::build() {
    indices.reserve(entries.size());
    for (std::size_t i = 0; i < entries.size(); ++i) {
        auto const& entry = entries[i];
        if (!paths.emplace(entry.path, entry.metadata.id).second)
            throw std::runtime_error("Duplicate virtual content path.");
        if (reserved_engine_id(entry.metadata.id)) {
            throw std::invalid_argument("Project asset uses a reserved Engine Content identity.");
        }
        if (auto const [position, added] = indices.emplace(entry.metadata.id, i); !added) {
            throw std::runtime_error(std::format("Duplicate asset ID {} in {} and {}", asset_id_string(entry.metadata.id),
                                                 path_text(entries[position->second].path), path_text(entry.path)));
        }
        for (auto const dependency : entry.metadata.dependencies) {
            incoming[dependency].push_back(entry.metadata.id);
        }
    }
    // Keep every manifest in the store (including incoming references and write
    // guards), but never publish a dangling reference into the authoring database.
    std::vector<std::size_t> unavailable;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        for (auto dependency : entries[i].metadata.dependencies) {
            if (!indices.contains(dependency) && !engine_asset(dependency)) {
                entries[i].missing_dependency = dependency;
                unavailable.push_back(i);
                break;
            }
        }
    }
    for (std::size_t i = 0; i < unavailable.size(); ++i) {
        auto const& entry = entries[unavailable[i]];
        if (auto const found = incoming.find(entry.metadata.id); found != incoming.end()) {
            for (auto referrer : found->second) {
                auto const index = indices.at(referrer);
                if (!entries[index].missing_dependency) {
                    entries[index].missing_dependency = entry.missing_dependency;
                    unavailable.push_back(index);
                }
            }
        }
    }
}

fs::path NativeAssetStore::asset_path(fs::path const& path) const {
    auto full = project_path(root_, path);
    if ((!same_path(full.extension(), L".tasset") && !same_path(full.extension(), L".tscene")) ||
        std::ranges::none_of(content_roots_, [&](auto const& root) {
            auto const relative = relative_to(full, root);
            return relative && !relative->empty();
        })) {
        throw std::invalid_argument("Choose a .tasset or .tscene path inside a project content root: " + path_text(path));
    }
    return full;
}

fs::path NativeAssetStore::folder_for(fs::path const& asset) const {
    if (auto const relative = relative_to(asset.parent_path(), content_roots_.front())) {
        return *relative;
    }
    return *relative_to(asset.parent_path(), root_);
}

NativeAssetEntry const* NativeAssetStore::find(AssetId const id) const {
    auto const found = index_.indices.find(id);
    return found == index_.indices.end() ? nullptr : &index_.entries[found->second];
}

NativeAssetEntry const& NativeAssetStore::require(AssetId const id) const {
    if (auto const* entry = find(id)) {
        return *entry;
    }
    throw std::invalid_argument("No native asset has ID " + asset_id_string(id));
}

NativeAssetEntry const& NativeAssetStore::require(AssetId const id, std::uint64_t expected_revision) const {
    auto const& entry = require(id);
    if (entry.metadata.revision != expected_revision) {
        throw std::runtime_error(std::format("The native asset revision changed from {} to {}: {}", expected_revision,
                                             entry.metadata.revision, path_text(entry.path)));
    }
    return entry;
}

std::string NativeAssetStore::read_current_manifest(NativeAssetEntry const& entry) const { return reader_->text(entry.manifest); }

void NativeAssetStore::check_unchanged(AssetId const id, std::uint64_t const expected_revision) const {
    auto const& entry = require(id, expected_revision);
    if (auto const opened = opened_fingerprints_.find(id);
        opened == opened_fingerprints_.end() || opened->second != opened_manifest_fingerprint(index_.fingerprints.at(id), entry)) {
        throw std::runtime_error("The native asset changed since it was opened. Reload it before editing: " + path_text(entry.path));
    }
}

AssetRecord NativeAssetStore::decode_entry(NativeAssetEntry const& entry) const {
    auto record = decode_native_asset(read_current_manifest(entry), reader_->access());
    if (record.id != entry.metadata.id || record.revision != entry.metadata.revision || record.kind() != entry.metadata.kind ||
        record.name != entry.metadata.name || record.dependencies() != entry.metadata.dependencies) {
        throw std::runtime_error("The native asset changed on disk. Rebuild the registry: " + path_text(entry.path));
    }
    record.folder = folder_for(entry.path);
    return record;
}

AssetRecord NativeAssetStore::load(AssetId const id) const { return decode_entry(require(id)); }

AssetRecord NativeAssetStore::defer_entry(NativeAssetEntry const& entry) const {
    auto const& metadata = entry.metadata;
    auto        provenance = metadata.import_provenance;
    if (provenance && !provenance->snapshot.files.empty())
        bind_import_snapshot(provenance->snapshot, reader_->access());
    // Capture the descriptor revision so undo snapshots survive later saves and moves.
    auto load_payload = [manifest = entry.manifest, reader = *reader_, path = entry.path] {
        try {
            return decode_native_asset(reader.text(manifest), reader.access()).payload;
        } catch (std::exception const& error) {
            throw std::runtime_error("Could not load " + path_text(path) + ": " + error.what());
        }
    };
    return {
        .id = metadata.id,
        .name = metadata.name,
        .folder = folder_for(entry.path),
        .source = metadata.source,
        .source_key = metadata.source_key,
        .revision = metadata.revision,
        .payload = {},
        .deferred_payload = std::make_shared<DeferredAssetPayload>(metadata.kind, metadata.dependencies, std::move(load_payload),
                                                                   metadata.texture_compression),
        .import_provenance = std::move(provenance),
    };
}

AssetDatabase NativeAssetStore::load_catalog() const {
    std::vector<AssetRecord> records;
    records.reserve(index_.entries.size());
    for (auto const& entry : index_.entries) {
        records.push_back(defer_entry(entry));
    }
    return AssetDatabase::from_records(records);
}

std::vector<AssetRecord> NativeAssetStore::load_closure(std::span<AssetId const> roots) const {
    std::vector<AssetRecord>                 records;
    std::vector<AssetId>                     pending(roots.begin(), roots.end());
    std::unordered_set<AssetId, AssetIdHash> visited;
    for (std::size_t i = 0U; i < pending.size(); ++i) {
        auto const id = pending[i];
        if (!id || engine_asset(id) || !visited.insert(id).second) {
            continue;
        }
        auto const& entry = require(id);
        records.push_back(defer_entry(entry));
        static_cast<void>(pending.insert(pending.end(), entry.metadata.dependencies.begin(), entry.metadata.dependencies.end()));
    }
    return records;
}

std::vector<AssetId> NativeAssetStore::references_to(AssetId const id) const {
    auto const found = index_.incoming.find(id);
    return found == index_.incoming.end() ? std::vector<AssetId>{} : found->second;
}

fs::path NativeAssetStore::checked_project_path(fs::path const& path) const { return project_path(root_, path); }

NativeAssetStore::AssetRelocations NativeAssetStore::stage_folder_move(fs::path const& from, fs::path const& to) {
    std::set<fs::path, PathLess> moved_assets;
    AssetRelocations             locations;
    for (auto asset = index_.entries.begin(); asset != index_.entries.end(); ++asset) {
        if (auto target = path_after_folder_move(asset->path, from, to)) {
            check_unchanged(asset->metadata.id, asset->metadata.revision);
            static_cast<void>(asset_folder(target->parent_path()));
            moved_assets.insert(asset->path);
            locations.emplace_back(std::addressof(*asset), std::move(*target));
        }
    }
    if (fs::is_directory(from))
        for (auto const& entry : fs::recursive_directory_iterator(from)) {
            auto const attributes = file_attributes(entry.path());
            if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0U) {
                throw std::invalid_argument("Folder operations cannot traverse links or junctions.");
            }
            if ((attributes & FILE_ATTRIBUTE_DIRECTORY) == 0U) {
                auto const extension = entry.path().extension();
                if (same_path(extension, L".tproject") ||
                    ((same_path(extension, L".tasset") || same_path(extension, L".tscene")) && !moved_assets.contains(entry.path()))) {
                    throw std::invalid_argument("A nested project or an untracked native asset prevents moving this folder.");
                }
            }
        }
    return locations;
}

void NativeAssetStore::accept_folder_move(AssetRelocations& locations) {
    for (auto& [entry, path] : locations) {
        auto node = index_.paths.extract(entry->path);
        node.key() = path;
        index_.paths.insert(std::move(node));
        entry->path.swap(path);
        accept_source_move(*entry);
    }
}
void NativeAssetStore::accept_source_move(NativeAssetEntry& entry) {
    auto const id = entry.metadata.id;
    index_.fingerprints.at(id) = generation_;
    opened_fingerprints_.at(id) = opened_manifest_fingerprint(generation_, entry);
}

fs::path NativeAssetStore::asset_folder_path(fs::path const& folder) const {
    if (folder.has_root_path()) {
        throw std::invalid_argument("Asset folders must be relative to a content root.");
    }
    if (content_roots_.empty()) {
        throw std::invalid_argument("This project has no content root.");
    }
    for (auto root = std::next(content_roots_.begin()); root != content_roots_.end(); ++root) {
        if (auto const relative = relative_to(folder, *relative_to(*root, root_))) {
            auto const destination = project_path(root_, *root / *relative);
            if (!relative_to(destination, *root)) {
                throw std::invalid_argument("The asset folder is outside its content root.");
            }
            return destination;
        }
    }
    auto const destination = project_path(root_, content_roots_.front() / folder);
    if (!relative_to(destination, content_roots_.front())) {
        throw std::invalid_argument("The asset folder is outside its content root.");
    }
    return destination;
}

fs::path NativeAssetStore::asset_folder(fs::path const& absolute_folder) const {
    if (!absolute_folder.is_absolute()) {
        throw std::invalid_argument("Choose an absolute folder inside the project content roots.");
    }
    auto const destination = project_path(root_, absolute_folder);
    if (DWORD const attributes = file_attributes(destination);
        attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0U) {
        throw std::invalid_argument("Choose a folder rather than a file.");
    }
    auto const owner = std::ranges::find_if(content_roots_, [&](auto const& root) { return relative_to(destination, root).has_value(); });
    if (owner == content_roots_.end()) {
        throw std::invalid_argument("Choose a folder inside the project content roots.");
    }
    auto const folder = *relative_to(destination, owner == content_roots_.begin() ? *owner : root_);
    if (!same_path(destination, asset_folder_path(folder))) {
        throw std::invalid_argument("This folder conflicts with another content root's name.");
    }
    return folder;
}

fs::path NativeAssetStore::catalog_path(AssetRecord const& record) const {
    auto const& entry = require(record.id);
    if (entry.metadata.name == record.name && folder_for(entry.path) == record.folder) {
        return entry.path;
    }
    return edited_path(record.id, record.name, record.folder);
}

fs::path NativeAssetStore::edited_path(AssetId const id, std::string_view const name, fs::path const& folder) const {
    auto const& entry = require(id);
    auto const  filename = name == entry.metadata.name ? entry.path.filename() : native_asset_filename(name, entry.metadata.kind);
    auto const  destination = folder == folder_for(entry.path) ? entry.path.parent_path() : asset_folder_path(folder);
    return asset_path(destination / filename);
}

void NativeAssetStore::refresh_for_write(std::span<NativeAssetWrite const> assets, std::span<NativeAssetDelete const> deletions) {
    TAJS_PROFILE_SCOPE_CATEGORY("Project refresh_for_write", diagnostics::Category::Asset);
    for (auto const& edit : assets) {
        if (edit.expected_revision) {
            check_unchanged(edit.record.id, *edit.expected_revision);
        }
    }
    for (auto const& edit : deletions) {
        check_unchanged(edit.id, edit.expected_revision);
    }
}

NativeAssetStore::StagedAssets NativeAssetStore::stage(std::span<NativeAssetWrite const>  assets,
                                                       std::span<NativeAssetDelete const> deletions) const {
    TAJS_PROFILE_SCOPE_CATEGORY("Project stage", diagnostics::Category::Asset);
    std::unordered_set<AssetId, AssetIdHash> removed;
    for (auto const& edit : deletions) {
        if (!removed.insert(edit.id).second) {
            throw std::invalid_argument("An asset can only be deleted once per transaction.");
        }
    }

    StagedAssets                                          result;
    auto&                                                 staged = result.records;
    auto&                                                 files = result.files;
    std::unordered_map<AssetId, std::size_t, AssetIdHash> pending;
    std::vector<AssetId>                                  validate;
    std::vector<AssetId>                                  changed_materials;
    for (auto const& edit : assets) {
        auto record = edit.record;
        if (!record.id || reserved_engine_id(record.id) || record.revision == 0U || !record.has_payload()) {
            throw std::invalid_argument("An asset write requires a payload, identity, and revision.");
        }
        if (removed.contains(record.id)) {
            throw std::invalid_argument("An asset cannot be updated and deleted in the same transaction.");
        }
        auto const* original = edit.expected_revision ? &require(record.id, *edit.expected_revision) : nullptr;
        if (original != nullptr) {
            if (record.revision <= original->metadata.revision || record.kind() != original->metadata.kind) {
                throw std::invalid_argument("Asset updates must keep their type and advance their revision.");
            }
        } else if (find(record.id) != nullptr) {
            throw std::invalid_argument("This asset ID already exists: " + asset_id_string(record.id));
        }

        auto destination = edit.path;
        if (destination.empty()) {
            if (original != nullptr) {
                destination = original->path;
            } else {
                destination = asset_folder_path(record.folder) / native_asset_filename(record.name, record.kind());
            }
        }
        destination = asset_path(destination);
        if (!same_path(destination.extension(), native_asset_extension(record.kind()))) {
            throw std::invalid_argument("Scenes use .tscene files and other assets use .tasset files.");
        }
        record.folder = folder_for(destination);
        if (record.is_deferred()) {
            record.payload = record.payload_data();
            record.deferred_payload.reset();
        }
        if (!pending.emplace(record.id, staged.size()).second) {
            throw std::invalid_argument("The transaction contains more than one write for the same asset.");
        }
        validate.push_back(record.id);
        if (original != nullptr && (record.kind() == AssetKind::Material || record.kind() == AssetKind::MaterialInstance)) {
            changed_materials.push_back(record.id);
        }
        if (record.kind() == AssetKind::Texture2D) {
            for (auto const id : references_to(record.id)) {
                if (auto const kind = require(id).metadata.kind;
                    !removed.contains(id) && (kind == AssetKind::Material || kind == AssetKind::MaterialInstance)) {
                    validate.push_back(id);
                }
            }
        }
        staged.push_back(std::move(record));
        files.push_back(
            {.previous = original != nullptr ? original->path : fs::path{}, .destination = std::move(destination), .contents = {}});
    }

    std::set<fs::path, PathLess> paths;
    for (auto const& file : files) {
        auto const occupied = index_.paths.find(file.destination);
        if ((occupied != index_.paths.end() && !removed.contains(occupied->second) && !pending.contains(occupied->second)) ||
            !paths.insert(file.destination).second || present(file.destination))
            throw std::runtime_error("A content item already exists: " + path_text(file.destination));
    }
    auto const has_slot = [&](AssetId const mesh, std::string_view const slot) {
        if (auto const* builtin = engine_asset(mesh)) {
            auto const* record = builtin->get<StaticMeshAsset>();
            return record && std::ranges::contains(record->slots, slot, &MaterialSlot::identifier);
        }
        if (auto const edit = pending.find(mesh); edit != pending.end()) {
            auto const* record = staged[edit->second].get<StaticMeshAsset>();
            return record != nullptr && std::ranges::contains(record->slots, slot, &MaterialSlot::identifier);
        }
        auto const* entry = find(mesh);
        return entry != nullptr && !removed.contains(mesh) && std::ranges::contains(entry->metadata.mesh_slots, slot);
    };
    auto const reject_slot_use = [](scene::MeshSlotReference const& reference, fs::path const& path) {
        throw std::invalid_argument(std::format("Material slot '{}' on mesh {} is missing for entity {} in {}.", reference.slot,
                                                asset_id_string(reference.mesh), reference.entity, path_text(path)));
    };
    auto const check_slots = [&](std::span<scene::MeshSlotReference const> references, fs::path const& path) {
        for (auto const& reference : references) {
            if (!has_slot(reference.mesh, reference.slot)) {
                reject_slot_use(reference, path);
            }
            auto const  edit = pending.find(reference.material);
            auto const* entry = find(reference.material);
            auto const* builtin = engine_asset(reference.material);
            auto const  kind = builtin                                                     ? std::optional(builtin->kind())
                               : edit != pending.end()                                     ? std::optional(staged[edit->second].kind())
                               : entry != nullptr && !removed.contains(reference.material) ? std::optional(entry->metadata.kind)
                                                                                           : std::nullopt;
            if (kind != AssetKind::Material && kind != AssetKind::MaterialInstance) {
                throw std::invalid_argument(std::format("Material slot '{}' for entity {} in {} needs a Material or Material Instance.",
                                                        reference.slot, reference.entity, path_text(path)));
            }
        }
    };
    for (std::size_t i = 0U; i < staged.size(); ++i) {
        auto const& record = staged[i];
        if (auto const* composition = record.get<SceneAsset>()) {
            auto const graph = scene::graph_references(composition->graph);
            check_slots(graph.mesh_slots, files[i].destination);
        }
        auto const* original = find(record.id);
        if (original == nullptr || !has_mesh_geometry(record.kind())) {
            continue;
        }
        for (auto const& slot : original->metadata.mesh_slots) {
            if (has_slot(record.id, slot)) {
                continue;
            }
            for (auto const referrer : references_to(record.id)) {
                if (pending.contains(referrer) || removed.contains(referrer)) {
                    continue;
                }
                auto const& entry = require(referrer);
                for (auto const& reference : entry.metadata.slot_references) {
                    if (reference.mesh == record.id && reference.slot == slot) {
                        reject_slot_use(reference, entry.path);
                    }
                }
            }
        }
    }

    for (auto const& edit : deletions) {
        auto const& entry = require(edit.id, edit.expected_revision);
        for (auto const referrer : references_to(edit.id)) {
            if (!removed.contains(referrer) && !pending.contains(referrer)) {
                throw std::invalid_argument(
                    std::format("Asset {} still has an asset reference from {}.", asset_id_string(edit.id), asset_id_string(referrer)));
            }
        }
        files.push_back({.previous = entry.path, .destination = {}, .contents = {}});
    }

    // A changed parent can invalidate an inherited hair IOR in an untouched instance.
    std::unordered_set<AssetId, AssetIdHash> material_descendants;
    for (std::size_t index = 0; index < changed_materials.size(); ++index) {
        auto const id = changed_materials[index];
        if (!material_descendants.insert(id).second) {
            continue;
        }
        for (auto const referrer : references_to(id)) {
            if (!removed.contains(referrer) && require(referrer).metadata.kind == AssetKind::MaterialInstance) {
                validate.push_back(referrer);
                changed_materials.push_back(referrer);
            }
        }
    }

    // Validate only the assets this operation changes and their relevant dependency graph.
    std::vector<AssetRecord>                 records;
    std::unordered_set<AssetId, AssetIdHash> visited;
    for (std::size_t i = 0U; i < validate.size(); ++i) {
        auto const id = validate[i];
        if (engine_asset(id) || !visited.insert(id).second) {
            continue;
        }
        if (removed.contains(id)) {
            throw std::invalid_argument("An asset in the staged dependency graph still references a deleted asset: " + asset_id_string(id));
        }
        if (auto const edit = pending.find(id); edit != pending.end()) {
            records.push_back(staged[edit->second]);
        } else {
            auto const& entry = require(id);
            auto const  kind = entry.metadata.kind;
            records.push_back(kind == AssetKind::Texture2D || kind == AssetKind::EnvironmentTexture ? defer_entry(entry)
                                                                                                    : decode_entry(entry));
        }
        auto const dependencies = records.back().dependencies();
        static_cast<void>(validate.insert(validate.end(), dependencies.begin(), dependencies.end()));
    }
    static_cast<void>(AssetDatabase::from_records(records));
    return result;
}

void NativeAssetStore::encode(StagedAssets& staged, project::CatalogWrite& writer) const {
    TAJS_PROFILE_SCOPE_CATEGORY("Project encode", diagnostics::Category::Asset);
    staged.objects.resize(staged.records.size());
    auto encode_one = [&](size_t i) {
        project::ObjectAccess access(root_);
        access.write = [&](auto const& hash, auto data) {
            writer.put(hash, data);
            staged.objects[i].push_back(hash);
        };
        access.retain = [&](auto const& hash, auto size) {
            if (!writer.contains(hash, size))
                return false;
            staged.objects[i].push_back(hash);
            return true;
        };
        staged.files[i].contents = encode_native_asset(staged.records[i], access);
    };
    // Scene graph reads may mutate ECS caches. Keep them on the owner.
    platform::parallel_files(staged.records.size(), [&](std::size_t index) {
        if (staged.records[index].kind() != AssetKind::Scene)
            encode_one(index);
    });
    for (std::size_t i = 0; i < staged.records.size(); ++i)
        if (staged.records[i].kind() == AssetKind::Scene)
            encode_one(i);
}

void NativeAssetStore::publish(project::CatalogWrite& writer, StagedAssets const& staged, std::span<NativeAssetDelete const> deletions) {
    TAJS_PROFILE_SCOPE_CATEGORY("Project publish", diagnostics::Category::Asset);
    if (staged.records.empty() && deletions.empty()) {
        writer.commit();
        ++generation_;
        return;
    }
    // Stage only changed documents. Prepare allocations before the durable commit.
    std::vector<NativeAssetEntry> changes(staged.records.size());
    for (auto const& deletion : deletions)
        writer.erase(asset_id_string(deletion.id));
    std::vector<std::string> summaries(staged.records.size());
    platform::parallel_files(staged.records.size(), [&](std::size_t i) {
        auto& entry = changes[i];
        entry.path = staged.files[i].destination;
        entry.metadata = inspect_native_asset(staged.files[i].contents, &summaries[i]);
        resolve_source(entry, root_);
    });
    // Vacate every old path first so one transaction can exchange two names.
    for (auto const& record : staged.records)
        if (find(record.id))
            writer.erase(asset_id_string(record.id));
    for (std::size_t i = 0; i < staged.records.size(); ++i) {
        auto const& record = staged.records[i];
        auto&       entry = changes[i];
        if (entry.metadata.id != record.id || entry.metadata.revision != record.revision || entry.metadata.kind != record.kind())
            throw std::runtime_error("Encoded manifest does not match the staged asset: " + path_text(entry.path));
        entry.manifest = writer.asset(entry.path.lexically_relative(root_), staged.files[i].contents, summaries[i], staged.objects[i]);
    }
    Index                                    additions;
    Fingerprints                             opened;
    std::unordered_set<AssetId, AssetIdHash> repaired;
    auto                                     edges = [&](AssetId dep) -> std::vector<AssetId>& {
        auto [it, first] = additions.incoming.try_emplace(dep);
        if (first)
            it->second = references_to(dep);
        return it->second;
    };
    auto detach = [&](NativeAssetEntry const& entry) {
        for (auto dep : entry.metadata.dependencies)
            std::erase(edges(dep), entry.metadata.id);
    };
    for (auto const& deletion : deletions)
        detach(*find(deletion.id));
    for (auto const& entry : changes) {
        auto const  id = entry.metadata.id;
        auto const* old = find(id);
        if (!old)
            additions.indices.emplace(id, 0);
        if ((!old && index_.incoming.contains(id)) || (old && old->missing_dependency))
            repaired.insert(id);
        if (!old || old->path != entry.path)
            additions.paths.emplace(entry.path, id);
        if (!old || old->metadata.dependencies != entry.metadata.dependencies) {
            if (old)
                detach(*old);
            for (auto dep : entry.metadata.dependencies)
                edges(dep).push_back(id);
        }
        additions.fingerprints.emplace(id, generation_ + 1);
        opened.emplace(id, opened_manifest_fingerprint(generation_ + 1, entry));
    }
    // A formerly absent target can restore an entire reverse closure.
    std::vector<AssetId> queue(repaired.begin(), repaired.end());
    for (size_t i = 0; i < queue.size(); ++i) {
        for (auto owner : references_to(queue[i])) {
            auto const* item = find(owner);
            if (!item || !item->missing_dependency || repaired.contains(owner))
                continue;
            if (std::ranges::all_of(item->metadata.dependencies, [&](auto dep) {
                    auto const* target = find(dep);
                    return repaired.contains(dep) || engine_asset(dep) || (target && !target->missing_dependency);
                })) {
                repaired.insert(owner);
                queue.push_back(owner);
            }
        }
    }
    auto const capacity = index_.entries.size() + additions.indices.size();
    if (capacity > index_.entries.capacity())
        index_.entries.reserve(std::max(capacity, index_.entries.capacity() * 2));
    auto prepare = [](auto& target, auto const& delta) {
        if (delta.empty())
            return;
        auto const growth = std::ranges::count_if(delta, [&](auto const& pair) { return !target.contains(pair.first); });
        if (growth && (target.size() + growth > target.bucket_count() * target.max_load_factor() || target.empty()))
            target.reserve(target.size() + growth);
    };
    prepare(index_.indices, additions.indices);
    prepare(index_.incoming, additions.incoming);
    prepare(index_.fingerprints, additions.fingerprints);
    prepare(opened_fingerprints_, opened);
    writer.commit();
    ++generation_;
    for (auto const& deletion : deletions) {
        auto const id = deletion.id;
        auto const pos = index_.indices.at(id);
        index_.paths.erase(index_.entries[pos].path);
        if (pos + 1 != index_.entries.size()) {
            index_.entries[pos] = std::move(index_.entries.back());
            index_.indices.at(index_.entries[pos].metadata.id) = pos;
        }
        index_.entries.pop_back();
        index_.indices.erase(id);
        index_.fingerprints.erase(id);
        opened_fingerprints_.erase(id);
    }
    for (auto& entry : changes) {
        auto const id = entry.metadata.id;
        if (auto it = index_.indices.find(id); it != index_.indices.end()) {
            auto& current = index_.entries[it->second];
            if (current.path != entry.path)
                index_.paths.erase(current.path);
            current = std::move(entry);
        } else {
            additions.indices.at(id) = index_.entries.size();
            index_.entries.push_back(std::move(entry));
        }
    }
    auto apply = [](auto& target, auto& delta) {
        while (!delta.empty()) {
            auto node = delta.extract(delta.begin());
            target.erase(node.key());
            target.insert(std::move(node));
        }
    };
    apply(index_.indices, additions.indices);
    apply(index_.paths, additions.paths);
    apply(index_.fingerprints, additions.fingerprints);
    apply(opened_fingerprints_, opened);
    for (auto const& [dep, owners] : additions.incoming)
        if (owners.empty())
            index_.incoming.erase(dep);
    std::erase_if(additions.incoming, [](auto const& pair) { return pair.second.empty(); });
    apply(index_.incoming, additions.incoming);
    for (auto id : repaired)
        if (auto it = index_.indices.find(id); it != index_.indices.end())
            index_.entries[it->second].missing_dependency = {};
}
} // namespace tajs::assets
