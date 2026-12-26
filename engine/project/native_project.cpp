#include "engine/core/diagnostics/diagnostics.h"
#include "engine/project/native_project.h"
#include "engine/project/source_relocation.h"
#include "engine/platform/mapped_file.h"

#include "engine/assets/engine_content.h"
#include "engine/scene/document_validation.h"
#include "engine/platform/native_file_transaction.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <format>
#include <iterator>
#include <stdexcept>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace tajs::scene {
namespace {
using Json = nlohmann::json;
namespace fs = std::filesystem;
using namespace project::native_files;

constexpr unsigned project_schema_version = 4U;

std::optional<fs::path> descriptor_in(fs::path const& directory) {
    if (!fs::is_directory(directory)) {
        return std::nullopt;
    }
    std::optional<fs::path> found;
    for (auto const& entry : fs::directory_iterator(directory)) {
        if (!is_native_project(entry.path()) || !entry.is_regular_file()) {
            continue;
        }
        if (found) {
            throw std::runtime_error("More than one .tproject descriptor in a project directory.");
        }
        found = entry.path();
    }
    return found;
}

fs::path content_path(std::string const& text) {
    auto path = utf8_path(text);
    if (path.empty() || path.has_root_path() || std::ranges::any_of(path, [](auto const& part) {
            return part.empty() || part == L"." || part == L".." || std::ranges::any_of(part.native(), invalid_filename_character);
        })) {
        throw std::invalid_argument("Content roots must be relative project directories.");
    }
    auto const first = *path.begin();
    if (same_path(first, L"Packs") || same_path(first, L"Sources") || _wcsnicmp(first.c_str(), L".tajs", 5U) == 0) {
        throw std::invalid_argument("Content roots must be separate from project storage and source management.");
    }
    return path.make_preferred();
}

void normalize_layout(ProjectContentLayout& layout) {
    if (layout.content_roots.empty()) {
        throw std::invalid_argument("Specify at least one project content root.");
    }
    for (auto& root : layout.content_roots) {
        root = content_path(path_text(root));
    }
}

NativeProjectDescriptor decode_project(Json const& json) {
    if (!json.at("schema_version").is_number_unsigned() || json.at("schema_version") != project_schema_version ||
        json.at("kind") != "project") {
        throw std::runtime_error("Unsupported native project schema.");
    }
    if (json.contains("startup_level") || json.contains("levels_root") || json.contains("render_defaults") ||
        json.contains("quality_profiles") || json.contains("quality_profile")) {
        throw std::invalid_argument("Unexpected legacy fields in a Scene project descriptor.");
    }
    auto const              startup = json.find("startup_scene");
    NativeProjectDescriptor descriptor{
        .id = assets::parse_asset_id(json.at("id").get<std::string>()),
        .name = json.at("name").get<std::string>(),
        .startup_scene =
            startup != json.end() && !startup->is_null() ? assets::parse_asset_id(startup->get<std::string>()) : assets::AssetId{},
        .render_settings = {.values = decode_render_settings(json.at("render_settings").dump()), .diagnostics = {}},
        .layout = {},
    };
    if (!descriptor.id || descriptor.name.find_first_not_of(" \t\r\n") == std::string::npos) {
        throw std::runtime_error("A project requires an identity and name.");
    }
    if (auto const diagnostics = json.find("diagnostics_settings"); diagnostics != json.end()) {
        descriptor.render_settings.diagnostics = decode_diagnostics_settings(diagnostics->dump());
    }
    if (auto const collision = json.find("mesh_import_collision"); collision != json.end()) {
        auto const& names = assets::shared_collision_names;
        auto const  it = std::ranges::find(names, collision->get<std::string>());
        if (it == names.end()) {
            throw std::invalid_argument("Unknown mesh import collision mode.");
        }
        descriptor.mesh_import_collision = static_cast<assets::SharedCollision>(it - names.begin());
    }
    validate_project_render_settings(descriptor.render_settings);
    if (auto const content = json.find("content_roots"); content != json.end()) {
        descriptor.layout.content_roots.clear();
        for (auto const& entry : content->get<std::vector<std::string>>()) {
            descriptor.layout.content_roots.push_back(content_path(entry));
        }
    }
    normalize_layout(descriptor.layout);
    return descriptor;
}

void write_render_settings(Json& json, ProjectRenderSettings const& settings) {
    validate_project_render_settings(settings);
    json["render_settings"] = Json::parse(encode_render_settings(settings.values));
    json["diagnostics_settings"] = Json::parse(encode_diagnostics_settings(settings.diagnostics));
}

std::string encode_project(NativeProjectDescriptor const& descriptor) {
    Json json{
        {"schema_version", project_schema_version},
        {"kind", "project"},
        {"id", assets::asset_id_string(descriptor.id)},
        {"name", descriptor.name},
        {"mesh_import_collision", assets::shared_collision_names.at(static_cast<unsigned>(descriptor.mesh_import_collision))},
        {"startup_scene", descriptor.startup_scene ? Json(assets::asset_id_string(descriptor.startup_scene)) : Json(nullptr)},
    };
    write_render_settings(json, descriptor.render_settings);
    if (descriptor.layout.content_roots != std::vector<fs::path>{L"Content"}) {
        auto roots = Json::array();
        for (auto const& root : descriptor.layout.content_roots) {
            roots.push_back(path_text(root));
        }
        json["content_roots"] = std::move(roots);
    }
    return json.dump(2) + '\n';
}

} // namespace

using namespace project::native_files;

bool is_native_project(fs::path const& path) { return same_path(path.extension(), L".tproject"); }
bool is_native_scene(fs::path const& path) { return same_path(path.extension(), L".tscene"); }

std::optional<fs::path> find_native_project(fs::path const& scene) {
    auto directory = fs::weakly_canonical(fs::absolute(scene)).parent_path();
    for (;;) {
        if (auto descriptor = descriptor_in(directory)) {
            return descriptor;
        }
        if (directory == directory.root_path()) {
            return std::nullopt;
        }
        directory = directory.parent_path();
    }
}

NativeProject::OpenDescriptor NativeProject::open_descriptor(fs::path const& descriptor_path, bool metadata_only) {
    OpenDescriptor opened{};
    opened.path = fs::weakly_canonical(fs::absolute(descriptor_path));
    if (!is_native_project(opened.path)) {
        throw std::invalid_argument("Expected a .tproject descriptor.");
    }
    opened.reader.emplace(opened.path);
    opened.snapshot = opened.reader->snapshot(metadata_only);
    opened.contents = std::move(opened.snapshot.descriptor);
    opened.descriptor = decode_project(Json::parse(opened.contents));
    return opened;
}

NativeProjectDescriptor NativeProject::read_descriptor(fs::path const& path) { return open_descriptor(path, true).descriptor; }

NativeProject::NativeProject(fs::path const& descriptor_path, assets::AssetDatabase* initial_catalog)
    : NativeProject(open_descriptor(descriptor_path), initial_catalog) {}

NativeProject::NativeProject(OpenDescriptor opened, assets::AssetDatabase* initial_catalog)
    : path_(std::move(opened.path)),
      assets_(path_, opened.descriptor.layout.content_roots, std::move(opened.reader), std::move(opened.snapshot), initial_catalog),
      descriptor_(std::move(opened.descriptor)), descriptor_contents_(std::move(opened.contents)) {}

std::vector<assets::AssetId> NativeProject::changed_assets(NativeProject const& other) const {
    auto const&                  before = assets_.opened_fingerprints_;
    auto const&                  after = other.assets_.opened_fingerprints_;
    std::vector<assets::AssetId> changed;
    for (auto const& [id, fingerprint] : before) {
        if (auto const found = after.find(id); found == after.end() || found->second != fingerprint) {
            changed.push_back(id);
        }
    }
    for (auto const& [id, fingerprint] : after) {
        if (!before.contains(id)) {
            changed.push_back(id);
        }
    }
    std::ranges::sort(changed);
    return changed;
}

std::vector<fs::path> NativeProject::content_mounts() const { return assets_.content_roots_; }

fs::path NativeProject::checked_content_path(fs::path const& path) const {
    auto const absolute = assets_.checked_project_path(path);
    if (std::ranges::none_of(assets_.content_roots_, [&](auto const& root) { return relative_to(absolute, root).has_value(); })) {
        throw std::invalid_argument("Choose a path inside a project content root.");
    }
    return absolute;
}

bool NativeProject::has_folder(fs::path const& path) const {
    return fs::is_directory(path) || std::ranges::contains(assets_.content_roots_, path) ||
           std::ranges::any_of(folders(), [&](auto const& folder) { return relative_to(folder, path).has_value(); }) ||
           std::ranges::any_of(assets_.entries(),
                               [&](auto const& entry) { return relative_to(entry.path.parent_path(), path).has_value(); });
}

std::vector<assets::NativeAssetEntry> NativeProject::scenes() const {
    std::vector<assets::NativeAssetEntry> result;
    std::ranges::copy_if(assets_.entries(), std::back_inserter(result),
                         [](auto const& entry) { return entry.metadata.kind == assets::AssetKind::Scene; });
    return result;
}

std::optional<fs::path> NativeProject::find_startup_scene() const {
    auto const* entry = assets_.find(descriptor_.startup_scene);
    return entry != nullptr && entry->metadata.kind == assets::AssetKind::Scene ? std::optional(entry->path) : std::nullopt;
}

fs::path NativeProject::startup_scene() const {
    if (auto path = find_startup_scene()) {
        return std::move(*path);
    }
    throw std::runtime_error("The startup Scene could not be found in the project.");
}

RenderSettings NativeProject::effective_render_settings() const { return descriptor_.render_settings.values; }

project::NativeDocumentWrite NativeProject::settings_write(ProjectRenderSettings const&   settings,
                                                           std::optional<assets::AssetId> startup) const {
    auto json = Json::parse(descriptor_contents_);
    write_render_settings(json, settings);
    if (startup)
        json["startup_scene"] = *startup ? Json(assets::asset_id_string(*startup)) : Json(nullptr);
    return {.path = path_, .expected_contents = descriptor_contents_, .contents = json.dump(2) + '\n'};
}

project::NativeDocumentWrite NativeProject::startup_write(assets::AssetId const startup) const {
    auto json = Json::parse(descriptor_contents_);
    json["startup_scene"] = startup ? Json(assets::asset_id_string(startup)) : Json(nullptr);
    return {.path = path_, .expected_contents = descriptor_contents_, .contents = json.dump(2) + '\n'};
}

assets::AssetRecord NativeProject::read_scene(fs::path const& source) const {
    auto const  path = assets_.asset_path(source);
    auto const  it = assets_.index_.paths.find(path);
    auto const* entry = it == assets_.index_.paths.end() ? nullptr : assets_.find(it->second);
    if (!entry || entry->metadata.kind != assets::AssetKind::Scene) {
        throw std::invalid_argument("No registered Scene at " + path_text(path));
    }
    return assets_.load(entry->metadata.id);
}

void NativeProject::edit_folder(fs::path const& folder, bool create) {
    auto const path = checked_content_path(folder);
    with_transaction_lock(path_.parent_path(), [&] {
        auto next = folders();
        if (create) {
            if (has_folder(path) || present(path))
                throw std::invalid_argument("A folder or file already exists.");
            next.push_back(path);
        } else {
            if (std::ranges::any_of(assets_.entries(), [&](auto const& item) { return relative_to(item.path, path).has_value(); }))
                throw std::invalid_argument("Remove the assets before deleting a folder.");
            std::erase_if(next, [&](auto const& item) { return relative_to(item, path).has_value(); });
        }
        std::ranges::sort(next);
        project::CatalogWrite writer(path_, false, assets_.generation_);
        writer.folders(next);
        writer.commit();
        ++assets_.generation_;
        assets_.folders_ = std::move(next);
    });
}

void NativeProject::relocate_content(fs::path const& source, fs::path const& destination, std::optional<FileIdentity> expected) {
    relocate_paths(checked_content_path(source), checked_content_path(destination), false, expected);
}

void NativeProject::repair_source_paths(fs::path const& source, fs::path const& destination) {
    relocate_paths(fs::absolute(source).lexically_normal(), fs::absolute(destination).lexically_normal(), true, {});
}

void NativeProject::relocate_paths(fs::path const& from, fs::path const& to, bool repair, std::optional<FileIdentity> expected) {
    with_transaction_lock(path_.parent_path(), [&] {
        bool const file = !repair && fs::is_regular_file(from);
        if (from == to) {
            return;
        }
        if (!repair && std::ranges::any_of(assets_.content_roots_, [&](auto const& root) { return relative_to(root, from).has_value(); })) {
            throw std::invalid_argument("A project content root cannot be moved with its folder.");
        }
        bool const case_only = same_path(from, to);
        if (!repair && !case_only && relative_to(to, from)) {
            throw std::invalid_argument("A folder cannot be placed inside itself.");
        }
        if (!repair && ((!file && !has_folder(from)) || (!case_only && (present(to) || has_folder(to))))) {
            throw std::invalid_argument("Choose an existing source folder and an unused name in an existing destination folder.");
        }
        if (assets_.reader_->snapshot(true).descriptor != descriptor_contents_) {
            throw std::invalid_argument("The project descriptor changed on disk. Reopen it before moving folders.");
        }
        auto locations = repair || file ? assets::NativeAssetStore::AssetRelocations{} : assets_.stage_folder_move(from, to);
        auto moved = [&](fs::path const& path) { return path_after_folder_move(path, from, to).value_or(path); };
        std::unordered_set<assets::AssetId, assets::AssetIdHash> verified;
        for (auto const& entry : assets_.entries()) {
            auto const& m = entry.metadata;
            if (!m.import_provenance)
                continue;
            if (!repair) {
                validate_source_move(m.source, *m.import_provenance, from, to);
                continue;
            }
            auto const next = moved(m.source);
            if (next == m.source || fs::exists(m.source))
                continue;
            if (!same_path(next.extension(), m.source.extension()))
                throw std::invalid_argument("Keep the import source extension or use Relink.");
            for (auto const& part : m.import_provenance->source_files()) {
                bool const primary =
                    same_path(part.path, m.import_provenance->inputs.empty() ? m.import_provenance->snapshot.primary : m.source.filename());
                auto const target = primary ? next : (next.parent_path() / part.path).lexically_normal();
                if (fs::file_size(target) != part.size)
                    throw std::invalid_argument("Source size changed: " + path_text(target));
                if (assets::hash_asset_bytes(platform::MappedFile(target).bytes()) != part.fingerprint)
                    throw std::invalid_argument("Source fingerprint changed: " + path_text(target));
                if (primary)
                    verified.insert(m.import_provenance->group);
            }
        }
        if (repair && verified.empty())
            throw std::invalid_argument("No missing sources with verified snapshots at this location.");
        std::vector<std::pair<assets::NativeAssetEntry*, assets::NativeAssetEntry>> updates;
        project::CatalogWrite                                                       writer(path_, false, assets_.generation_);
        for (auto& entry : assets_.index_.entries) {
            auto const& m = entry.metadata;
            if (!m.import_provenance || (repair && !verified.contains(m.import_provenance->group)))
                continue;
            auto const next = moved(m.source);
            if (next == m.source)
                continue;
            auto  doc = Json::parse(assets_.read_current_manifest(entry));
            auto& locator = doc.at("source");
            auto  relative = next.lexically_relative(path_.parent_path());
            locator["path"] = path_text(relative.empty() || *relative.begin() == L".." ? next : relative);
            locator["original_path"] = path_text(next);
            if (locator.contains("inputs"))
                for (auto& input : locator.at("inputs"))
                    if (input.at("path") == path_text(m.source.filename()))
                        input["path"] = path_text(next.filename());
            if (locator.contains("snapshot")) {
                auto const& primary = m.import_provenance->snapshot.primary;
                if (primary != next.filename())
                    locator["snapshot_primary"] = path_text(primary);
                else
                    locator.erase("snapshot_primary");
            }
            auto        manifest = doc.dump();
            std::string summary;
            auto&       staged = updates.emplace_back(&entry, entry).second;
            staged.metadata = assets::inspect_native_asset(manifest, &summary);
            staged.metadata.source = next;
            staged.manifest = writer.update_source(assets::asset_id_string(m.id), manifest, summary);
        }
        auto folders_next = folders();
        if (!repair && !file) {
            for (auto& path : folders_next)
                if (auto next = path_after_folder_move(path, from, to))
                    path = std::move(*next);
            std::ranges::sort(folders_next);
            writer.folders(folders_next);
            for (auto const& [entry, target] : locations)
                writer.move(assets::asset_id_string(entry->metadata.id), target.lexically_relative(path_.parent_path()));
        }
        // Check under the project lock, after staging. A different writer
        // can replace the source while the command waits for this lock.
        if (!repair && file_identity(from) != expected) {
            throw std::invalid_argument("The original project item was removed or replaced: " + path_text(from));
        }
        bool const ordinary = !repair && expected.has_value();
        if (ordinary) {
            fs::create_directories(to.parent_path());
            move_file(from, to);
        }
        try {
            writer.commit();
        } catch (...) {
            if (ordinary)
                move_file(to, from);
            throw;
        }
        ++assets_.generation_;
        assets_.folders_ = std::move(folders_next);
        for (auto& [entry, updated] : updates) {
            *entry = std::move(updated);
            assets_.accept_source_move(*entry);
        }
        assets_.accept_folder_move(locations);
    });
}

void NativeProject::validate_scenes(std::span<assets::AssetRecord const>       records,
                                    std::span<assets::NativeAssetDelete const> deletions) const {
    TAJS_PROFILE_SCOPE_CATEGORY("Project validate_scenes", diagnostics::Category::Asset);
    auto const removed = [&](assets::AssetId const id) { return std::ranges::contains(deletions, id, &assets::NativeAssetDelete::id); };
    std::unordered_map<assets::AssetId, assets::AssetRecord, assets::AssetIdHash> prospective;
    std::vector<assets::AssetId>                                                  scenes;
    std::vector<assets::AssetId>                                                  pending;
    for (auto const& record : records) {
        prospective.emplace(record.id, record);
        if (record.kind() == assets::AssetKind::Scene) {
            scenes.push_back(record.id);
        }
        if (auto const* original = assets_.find(record.id);
            original && asset_edit_affects_graph_validation(assets_.defer_entry(*original), record)) {
            pending.push_back(record.id);
        }
    }
    auto const record_for = [&](assets::AssetId const id) -> assets::AssetRecord const& {
        if (auto const found = prospective.find(id); found != prospective.end()) {
            return found->second;
        }
        if (removed(id)) {
            throw std::invalid_argument("A saved Scene still references a deleted asset: " + assets::asset_id_string(id));
        }
        return prospective.emplace(id, assets_.defer_entry(assets_.require(id))).first->second;
    };
    std::unordered_set<assets::AssetId, assets::AssetIdHash> affected;
    for (std::size_t index = 0; index < pending.size(); ++index) {
        auto const id = pending[index];
        if (!affected.insert(id).second || removed(id)) {
            continue;
        }
        if (record_for(id).kind() == assets::AssetKind::Scene && !std::ranges::contains(scenes, id)) {
            scenes.push_back(id);
        }
        auto const referrers = assets_.references_to(id);
        pending.insert(pending.end(), referrers.begin(), referrers.end());
    }
    for (auto const id : scenes) {
        auto const&                                              record = record_for(id);
        auto                                                     dependencies = record.dependencies();
        std::vector<assets::AssetRecord>                         closure;
        std::unordered_set<assets::AssetId, assets::AssetIdHash> loaded;
        for (std::size_t index = 0; index < dependencies.size(); ++index) {
            auto const dependency = dependencies[index];
            if (!assets::engine_asset(dependency) && loaded.insert(dependency).second) {
                auto const& input = record_for(dependency);
                closure.push_back(input);
                auto const references = input.dependencies();
                dependencies.insert(dependencies.end(), references.begin(), references.end());
            }
        }
        try {
            validate_authored_scene(record.get<assets::SceneAsset>()->graph, assets::AssetDatabase::from_records(closure));
        } catch (std::invalid_argument const& error) {
            throw std::invalid_argument(std::format("Saved Scene '{}' would become invalid. {}", record.name, error.what()));
        }
    }
}

void NativeProject::write(std::span<assets::NativeAssetWrite const> writes, std::span<project::NativeDocumentWrite const> documents,
                          std::span<assets::NativeAssetDelete const> deletions) {
    TAJS_PROFILE_SCOPE_CATEGORY("Project write", diagnostics::Category::Asset);
    if (writes.empty() && documents.empty() && deletions.empty()) {
        return;
    }
    if (documents.size() > 1U) {
        throw std::invalid_argument("A project transaction can only update its descriptor once.");
    }
    with_transaction_lock(path_.parent_path(), [&] {
        auto const root = path_.parent_path();
        bool const creating = descriptor_contents_.empty();
        if (creating && descriptor_in(root)) {
            throw std::runtime_error("The directory already contains a native project.");
        }
        auto const  header = creating ? project::CatalogSnapshot{} : assets_.reader_->snapshot(true);
        auto const& contents = header.descriptor;
        auto const  on_disk = creating ? descriptor_ : decode_project(Json::parse(contents));
        if (on_disk.id != descriptor_.id || on_disk.layout.content_roots != descriptor_.layout.content_roots) {
            throw std::runtime_error("The project identity or content roots changed on disk. Reopen the project before editing.");
        }
        auto next = on_disk;
        auto next_contents = documents.empty() ? std::string{} : documents.front().contents;
        if (!documents.empty()) {
            auto const& edit = documents.front();
            if (!same_path(assets_.checked_project_path(edit.path), path_) ||
                (creating ? edit.expected_contents.has_value() : edit.expected_contents != std::optional(descriptor_contents_))) {
                throw std::invalid_argument("Only this project's open descriptor may be updated in its transaction.");
            }
            if (contents != descriptor_contents_) {
                throw std::runtime_error("The project document changed since editing began: " + path_text(path_));
            }
            next = decode_project(Json::parse(edit.contents));
            if (next.id != on_disk.id || next.layout.content_roots != on_disk.layout.content_roots) {
                throw std::invalid_argument("Project publication must preserve the project identity and mounted roots.");
            }
        }
        project::CatalogWrite writer(path_, creating, header.generation);
        // Preserve the opened snapshot on conflicts and failed publications.
        std::optional<assets::NativeAssetStore> previous;
        if (header.generation != assets_.generation_) {
            previous.emplace(assets_);
            assets_.scan(assets_.reader_->snapshot());
        }
        try {
            assets_.refresh_for_write(writes, deletions);
            auto staged = assets_.stage(writes, deletions);
            validate_scenes(staged.records, deletions);
            if (next.startup_scene) {
                auto const* existing = assets_.find(next.startup_scene);
                auto const  pending = std::ranges::find(staged.records, next.startup_scene, &assets::AssetRecord::id);
                bool const  saved = existing && existing->metadata.kind == assets::AssetKind::Scene &&
                                    !std::ranges::contains(deletions, next.startup_scene, &assets::NativeAssetDelete::id);
                // An already missing startup stays designated during recovery. Never
                // allow a new dangling designation or remove a present startup.
                bool const recovering = !creating && !existing && on_disk.startup_scene == next.startup_scene;
                if (!recovering && !saved && (pending == staged.records.end() || pending->kind() != assets::AssetKind::Scene)) {
                    throw std::invalid_argument("Choose a saved Scene as the startup Scene.");
                }
            }
            if (!documents.empty()) {
                staged.files.push_back({creating ? fs::path{} : path_, path_, documents.front().contents});
            }
            check_edits(staged.files);
            if (!documents.empty())
                writer.descriptor(documents.front().contents);
            assets_.encode(staged, writer);
            assets_.publish(writer, staged, deletions);
        } catch (...) {
            if (previous)
                assets_ = std::move(*previous);
            throw;
        }
        if (creating)
            assets_.reader_.emplace(path_);
        if (!documents.empty()) {
            static_assert(std::is_nothrow_move_assignable_v<NativeProjectDescriptor>);
            descriptor_ = std::move(next);
            descriptor_contents_ = std::move(next_contents);
        }
    });
}

void NativeProject::set_startup_scene(assets::AssetId const id) {
    auto const edit = startup_write(id);
    write({}, std::span(&edit, 1));
}

void NativeProject::delete_scene(assets::NativeAssetDelete const& deletion, assets::AssetId const replacement) {
    bool const deleting_startup = deletion.id == descriptor_.startup_scene;
    if (deleting_startup && (!replacement || replacement == deletion.id)) {
        throw std::invalid_argument("Choose a replacement before deleting the startup Scene.");
    }
    if (!deleting_startup && replacement) {
        throw std::invalid_argument("A startup replacement applies only when deleting the startup Scene.");
    }
    auto const* entry = assets_.find(deletion.id);
    if (!entry || entry->metadata.kind != assets::AssetKind::Scene) {
        throw std::invalid_argument("Choose a saved Scene to delete.");
    }
    if (deleting_startup) {
        auto const edit = startup_write(replacement);
        write({}, std::span(&edit, 1), std::span(&deletion, 1));
    } else {
        write({}, {}, std::span(&deletion, 1));
    }
}

std::unique_ptr<NativeProject> NativeProject::create(fs::path const& destination, std::string name, assets::AssetDatabase const& database,
                                                     assets::AssetId const startup, ProjectContentLayout layout,
                                                     ProjectRenderSettings settings, std::span<assets::NativeAssetWrite const> paths) {
    normalize_layout(layout);
    auto const path = fs::weakly_canonical(fs::absolute(destination));
    if (!is_native_project(path)) {
        throw std::invalid_argument("Use a .tproject descriptor for the new project.");
    }
    std::vector<assets::NativeAssetWrite> writes;
    writes.reserve(database.records().size());
    for (auto const& asset : database.records()) {
        auto const edit = std::ranges::find_if(paths, [&](auto const& entry) { return entry.record.id == asset.id; });
        writes.push_back({.record = asset, .expected_revision = {}, .path = edit != paths.end() ? edit->path : fs::path{}});
    }
    static_cast<void>(fs::create_directories(path.parent_path()));
    OpenDescriptor opened{.path = path,
                          .descriptor = {.id = assets::new_asset_id(),
                                         .name = std::move(name),
                                         .startup_scene = startup,
                                         .render_settings = std::move(settings),
                                         .layout = std::move(layout)},
                          .contents = {}};
    auto           project = std::unique_ptr<NativeProject>(new NativeProject(std::move(opened)));
    auto const     descriptor =
        project::NativeDocumentWrite{.path = path, .expected_contents = std::nullopt, .contents = encode_project(project->descriptor())};
    project->write(writes, std::span(&descriptor, 1));
    return project;
}

void create_native_project(fs::path const& destination, std::string name, ProjectContentLayout layout) {
    assets::AssetDatabase database;
    auto const            startup = database.create("Main", assets::SceneAsset{create_default_scene()}, L"Scenes");
    static_cast<void>(NativeProject::create(destination, std::move(name), database, startup, std::move(layout)));
}

void create_native_project(fs::path const& destination, std::string name, assets::AssetDatabase const& database,
                           assets::AssetId const startup) {
    static_cast<void>(NativeProject::create(destination, std::move(name), database, startup));
}

OpenedScene open_scene(fs::path const& source) {
    if (!is_native_project(source) && !is_native_scene(source)) {
        throw std::invalid_argument("Open a .tproject or .tscene document.");
    }
    auto const descriptor = is_native_project(source) ? std::optional(source) : find_native_project(source);
    if (!descriptor) {
        auto const  record = assets::decode_native_asset(read_text(source), source.parent_path());
        auto const* scene = record.get<assets::SceneAsset>();
        if (!scene) {
            throw std::invalid_argument("Expected a native Scene document.");
        }
        if (std::ranges::any_of(record.dependencies(), [](auto id) { return !assets::engine_asset(id); })) {
            throw std::runtime_error("This Scene needs its owning .tproject.");
        }
        validate_authored_scene(scene->graph, {});
        return {.document = scene->graph, .assets = {}};
    }
    NativeProject project(*descriptor);
    OpenedScene   opened;
    auto const    record = project.read_scene(is_native_project(source) ? project.startup_scene() : source);
    auto const    references = record.dependencies();
    opened.document = record.get<assets::SceneAsset>()->graph;
    opened.assets = assets::AssetDatabase::from_records(project.asset_store().load_closure(references));
    validate_authored_scene(opened.document, opened.assets);
    opened.render_settings = project.effective_render_settings();
    return opened;
}

} // namespace tajs::scene
