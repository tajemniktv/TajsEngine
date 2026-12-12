#include "engine/project/native_project.h"

#include "engine/assets/engine_content.h"
#include "engine/entity_graph/native_graph_json.h"
#include "engine/scene/scene_instances.h"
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
    if (same_path(first, L"Bulk") || same_path(first, L"Sources") || _wcsnicmp(first.c_str(), L".tajs", 5U) == 0) {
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
        throw std::runtime_error("Unsupported native project schema. Run the explicit Scene upgrade for legacy projects.");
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

NativeProject::OpenDescriptor NativeProject::open_descriptor(fs::path const& descriptor_path) {
    OpenDescriptor opened{};
    opened.path = fs::weakly_canonical(fs::absolute(descriptor_path));
    if (!is_native_project(opened.path)) {
        throw std::invalid_argument("Expected a .tproject descriptor.");
    }
    with_transaction_lock(opened.path.parent_path(), [&] {
        opened.contents = read_text(opened.path);
        opened.descriptor = decode_project(Json::parse(opened.contents));
    });
    return opened;
}

NativeProject::NativeProject(fs::path const& descriptor_path) : NativeProject(open_descriptor(descriptor_path)) {}

NativeProject::NativeProject(OpenDescriptor opened)
    : path_(std::move(opened.path)), assets_(path_.parent_path(), opened.descriptor.layout.content_roots),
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

std::vector<assets::NativeAssetEntry> NativeProject::scenes() const {
    std::vector<assets::NativeAssetEntry> result;
    std::ranges::copy_if(assets_.entries(), std::back_inserter(result),
                         [](auto const& entry) { return entry.metadata.kind == assets::AssetKind::Scene; });
    return result;
}

std::optional<fs::path> NativeProject::find_startup_scene() const {
    auto const* entry = assets_.find(descriptor_.startup_scene);
    return entry != nullptr && entry->metadata.kind == assets::AssetKind::Scene && fs::is_regular_file(entry->path)
               ? std::optional(entry->path)
               : std::nullopt;
}

fs::path NativeProject::startup_scene() const {
    if (auto path = find_startup_scene()) {
        return std::move(*path);
    }
    throw std::runtime_error("The startup Scene could not be found in the project.");
}

RenderSettings NativeProject::effective_render_settings() const { return descriptor_.render_settings.values; }

project::NativeDocumentWrite NativeProject::settings_write(ProjectRenderSettings const& settings) const {
    auto json = Json::parse(descriptor_contents_);
    write_render_settings(json, settings);
    return {.path = path_, .expected_contents = descriptor_contents_, .contents = json.dump(2) + '\n'};
}

project::NativeDocumentWrite NativeProject::startup_write(assets::AssetId const startup) const {
    auto json = Json::parse(descriptor_contents_);
    json["startup_scene"] = startup ? Json(assets::asset_id_string(startup)) : Json(nullptr);
    return {.path = path_, .expected_contents = descriptor_contents_, .contents = json.dump(2) + '\n'};
}

assets::AssetRecord NativeProject::read_scene(fs::path const& source) const {
    auto const path = assets_.asset_path(source);
    auto const entry = std::ranges::find_if(assets_.entries(), [&](auto const& item) { return same_path(item.path, path); });
    if (entry == assets_.entries().end() || entry->metadata.kind != assets::AssetKind::Scene) {
        throw std::invalid_argument("No registered Scene at " + path_text(path));
    }
    return assets_.load(entry->metadata.id);
}

void NativeProject::relocate_content_folder(fs::path const& source, fs::path const& destination) {
    assets_.with_read_lock([&] {
        auto const from = checked_content_path(source);
        auto const to = checked_content_path(destination);
        if (from == to) {
            return;
        }
        if (std::ranges::any_of(assets_.content_roots_, [&](auto const& root) { return relative_to(root, from).has_value(); })) {
            throw std::invalid_argument("A project content root cannot be moved with its folder.");
        }
        bool const case_only = same_path(from, to);
        if (!case_only && relative_to(to, from)) {
            throw std::invalid_argument("A folder cannot be placed inside itself.");
        }
        if (!fs::is_directory(from) || !fs::is_directory(to.parent_path()) || (!case_only && present(to))) {
            throw std::invalid_argument("Choose an existing source folder and an unused name in an existing destination folder.");
        }
        if (read_text(path_) != descriptor_contents_) {
            throw std::invalid_argument("The project descriptor changed on disk. Reopen it before moving folders.");
        }
        auto locations = assets_.stage_folder_move(from, to);
        move_file(from, to);
        assets_.accept_folder_move(locations);
    });
}

void NativeProject::validate_scenes(std::span<assets::AssetRecord const>       records,
                                    std::span<assets::NativeAssetDelete const> deletions) const {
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
    if (writes.empty() && documents.empty() && deletions.empty()) {
        return;
    }
    if (documents.size() > 1U) {
        throw std::invalid_argument("A project transaction can only update its descriptor once.");
    }
    assets_.with_read_lock([&] {
        auto const root = path_.parent_path();
        bool const creating = descriptor_contents_.empty();
        if (creating && descriptor_in(root)) {
            throw std::runtime_error("The directory already contains a native project.");
        }
        auto const contents = creating ? std::string{} : read_text(path_);
        auto const on_disk = creating ? descriptor_ : decode_project(Json::parse(contents));
        if (on_disk.id != descriptor_.id || on_disk.layout.content_roots != descriptor_.layout.content_roots) {
            throw std::runtime_error("The project identity or content roots changed on disk. Reopen the project before editing.");
        }
        auto next = on_disk;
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
        assets_.encode(staged);
        publish_files(root, staged.files);
        assets_.accept(staged, deletions);
        if (!documents.empty()) {
            static_assert(std::is_nothrow_move_assignable_v<NativeProjectDescriptor>);
            descriptor_ = std::move(next);
            descriptor_contents_ = std::move(staged.files.back().contents);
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
    project.asset_store().with_read_lock([&] {
        auto const record = project.read_scene(is_native_project(source) ? project.startup_scene() : source);
        auto const references = record.dependencies();
        opened.document = record.get<assets::SceneAsset>()->graph;
        opened.assets = assets::AssetDatabase::from_records(project.asset_store().load_closure(references));
        validate_authored_scene(opened.document, opened.assets);
        opened.render_settings = project.effective_render_settings();
    });
    return opened;
}

namespace {

struct LegacyProject {
    NativeProjectDescriptor descriptor;
    fs::path                levels_root;
};

LegacyProject decode_legacy_project(Json json) {
    auto const& version = json.at("schema_version");
    if (!version.is_number_unsigned() || (version != 1 && version != 2 && version != 3) || json.at("kind") != "project") {
        throw std::invalid_argument("Unsupported native project schema for Scene upgrade.");
    }
    auto const version_number = version.get<unsigned>();
    fs::path   levels_root;
    if (auto const levels = json.find("levels_root"); levels != json.end()) {
        levels_root = content_path(levels->get<std::string>());
        json.erase(levels);
    }
    if (version_number < 3) {
        auto const startup = json.find("startup_level");
        json["startup_scene"] = startup == json.end() ? Json(nullptr) : *startup;
        json.erase("startup_level");
    }
    if (version_number == 1) {
        if (json.contains("render_settings")) {
            throw std::invalid_argument("Schema-one project has ambiguous render settings.");
        }
        auto const defaults = json.find("render_defaults");
        auto const profiles = json.find("quality_profiles");
        auto const render =
            migrate_legacy_render_settings(defaults == json.end() ? "{}" : defaults->dump(),
                                           profiles == json.end() ? "{}" : profiles->dump(), json.value("quality_profile", ""));
        json["render_settings"] = Json::parse(encode_render_settings(render));
        json.erase("render_defaults");
        json.erase("quality_profiles");
        json.erase("quality_profile");
    }
    json["schema_version"] = project_schema_version;
    auto descriptor = decode_project(json);
    if (levels_root.empty()) {
        levels_root = descriptor.layout.content_roots.front() / L"Levels";
    }
    return {std::move(descriptor), std::move(levels_root)};
}

assets::AssetRecord decode_legacy_level(std::string_view contents, fs::path const& root) {
    using namespace document_json;
    auto const json = parse_json(contents);
    require_fields(json, {"format", "schema_version", "id", "name", "revision", "settings", "graph"});
    if (read_unsigned(json.at("schema_version")) != 1U || json.at("format") != "tajs-level") {
        throw std::invalid_argument("Unsupported native Level schema for Scene upgrade.");
    }
    SceneDocument document(native_graph_json::decode_for_scene_upgrade(json.at("graph"), root));
    native_graph_json::decode_scene_settings(json.at("settings"), document);
    validate_scene_foliage(document);
    return {.id = read_id(json.at("id")),
            .name = json.at("name").get<std::string>(),
            .folder = {},
            .source = {},
            .source_key = {},
            .revision = read_unsigned(json.at("revision")),
            .payload = std::make_shared<assets::AssetPayload const>(assets::SceneAsset{std::move(document)}),
            .import_provenance = {}};
}

using LegacyCatalog = std::vector<std::pair<fs::path, assets::AssetRecord>>;

fs::path scene_upgrade_destination(fs::path source, fs::path const& project_root, std::vector<fs::path> const& mounts,
                                   fs::path const& levels_root) {
    if (std::ranges::none_of(mounts, [&](auto const& mount) { return relative_to(source, mount).has_value(); })) {
        source = mounts.front() / L"Scenes" / *relative_to(source, levels_root);
    }
    return project_path(project_root, source.replace_extension(L".tscene"));
}

void collect_legacy_levels(LegacyCatalog& catalog, fs::path const& root, std::vector<fs::path> const& mounts, fs::path const& levels_root) {
    auto discovery = mounts;
    if (std::ranges::none_of(mounts, [&](auto const& mount) { return relative_to(levels_root, mount).has_value(); })) {
        std::erase_if(discovery, [&](auto const& mount) { return relative_to(mount, levels_root).has_value(); });
        discovery.push_back(levels_root);
    }
    for (auto const& mount : discovery) {
        if (!fs::is_directory(mount)) {
            continue;
        }
        for (auto walk = fs::recursive_directory_iterator(mount); walk != fs::recursive_directory_iterator{}; ++walk) {
            auto const& entry = *walk;
            if (entry.is_directory()) {
                if (fs::weakly_canonical(entry.path()) != entry.path()) {
                    walk.disable_recursion_pending();
                }
                continue;
            }
            if (entry.is_regular_file() && same_path(entry.path().extension(), L".tlevel")) {
                auto const path = project_path(root, entry.path());
                auto       record = decode_legacy_level(read_text(path), root);
                auto const folder = scene_upgrade_destination(path, root, mounts, levels_root).parent_path();
                auto const primary = relative_to(folder, mounts.front());
                record.folder = primary ? *primary : *relative_to(folder, root);
                catalog.emplace_back(path, std::move(record));
            }
        }
    }
}

assets::AssetDatabase catalog_for(LegacyCatalog const& catalog) {
    std::vector<assets::AssetRecord> records;
    records.reserve(catalog.size());
    for (auto const& entry : catalog) {
        records.push_back(entry.second);
    }
    return assets::AssetDatabase::from_records(records);
}

using MemberPath = std::vector<SceneEntityKey>;

std::vector<ScenePropertyOverride>& overrides_at(std::vector<SceneEntityOverride>& entries, MemberPath const& path) {
    auto const existing = std::ranges::find(entries, path, &SceneEntityOverride::path);
    if (existing != entries.end()) {
        return existing->properties;
    }
    return entries.emplace_back(path, std::vector<ScenePropertyOverride>{}).properties;
}

bool root_pose_or_name(ScenePropertyOverride const& override) {
    auto const& field = override.property;
    return field == "/position" || field.starts_with("/position/") || field == "/basis" || field == "/rotation_degrees" ||
           field == "/scale" || field == "/name";
}

SceneDocument convert_legacy_placements(SceneDocument const& graph, assets::AssetDatabase const& legacy) {
    auto const before = resolve_scene_upgrade_legacy(graph, legacy);
    auto       converted = graph;
    for (auto entity : graph.records()) {
        if (!entity.composition || !entity.composition->merge_legacy_root) {
            continue;
        }
        auto& instance = *entity.composition;
        instance.merge_legacy_root = false;
        if (auto const* origin = scene_origin(before, entity.id)) {
            auto const authored = native_graph_json::encode_entity(entity);
            auto const components = authored.find("components");
            auto const owns_foliage = std::ranges::any_of(graph.foliage, [&](auto const& foliage) { return foliage.terrain == entity.id; });
            auto const editable = std::ranges::find(instance.overrides, origin->path, &SceneEntityOverride::path);
            if (editable != instance.overrides.end()) {
                std::erase_if(editable->properties, [&](auto const& item) {
                    auto const& property = item.property;
                    return root_pose_or_name(item) ||
                           (owns_foliage && (property == "/components/terrain" || property.starts_with("/components/terrain/") ||
                                             property == "/components/static_mesh" || property.starts_with("/components/static_mesh/")));
                });
                if (editable->properties.empty()) {
                    instance.overrides.erase(editable);
                }
            }
            // Legacy instances used the local pose, put local components on the inherited entity, and then applied its overrides.
            // Recreate that component order on the same origin path before making the inherited root's pose relative to its new parent.
            if (components != authored.end() || owns_foliage) {
                auto& baseline = overrides_at(instance.placement_baseline, origin->path);
                if (components != authored.end()) {
                    for (auto const& [kind, component] : components->items()) {
                        if (!owns_foliage || (kind != "terrain" && kind != "static_mesh")) {
                            baseline.push_back({"/components/" + kind, component.dump()});
                        }
                    }
                }
                if (owns_foliage) {
                    baseline.push_back({"/components/terrain", std::nullopt});
                    baseline.push_back({"/components/static_mesh", std::nullopt});
                }
            }
            entity.components = {};
            if (owns_foliage) {
                // The foliage layer keeps its authored support ID and the effective geometry it had before conversion.
                auto const support = before.graph.record(entity.id);
                entity.components.terrain = support.components.terrain;
                entity.components.static_mesh = support.components.static_mesh;
            }
            auto& pose = overrides_at(instance.placement_baseline, MemberPath{origin->path.front()});
            pose.push_back({"/position", "[0,0,0]"});
            pose.push_back({"/basis", std::nullopt});
            pose.push_back({"/rotation_degrees", std::nullopt});
            pose.push_back({"/scale", std::nullopt});
        }
        converted.replace(std::move(entity));
    }
    return converted;
}

SceneDocument convert_legacy_selectors(SceneDocument graph, SceneDocument const& previous, assets::AssetDatabase const& legacy,
                                       assets::AssetDatabase const& converted) {
    if (graph.active_camera == 0U && graph.active_environment == 0U && graph.active_sun == 0U) {
        return graph;
    }
    auto const before = resolve_scene_upgrade_legacy(previous, legacy);
    auto const after = resolve_scene_instances(graph, converted);
    for (auto* selector : {&graph.active_camera, &graph.active_environment, &graph.active_sun}) {
        if (auto const* old = scene_origin(before, *selector)) {
            auto const next = std::ranges::find_if(
                after.origins, [&](auto const& origin) { return origin.instance == old->instance && origin.path == old->path; });
            if (next == after.origins.end()) {
                throw std::invalid_argument("The Scene upgrade could not preserve an inherited active component.");
            }
            *selector = next->entity;
        }
    }
    return graph;
}

} // namespace

std::vector<SceneUpgrade> upgrade_scenes(fs::path const& descriptor_path, bool publish) {
    auto const path = fs::weakly_canonical(fs::absolute(descriptor_path));
    if (!is_native_project(path)) {
        throw std::invalid_argument("Expected a .tproject descriptor for Scene upgrade.");
    }
    auto const                root = path.parent_path();
    std::vector<SceneUpgrade> upgrades;
    with_transaction_lock(root, [&] {
        auto const json = Json::parse(read_text(path));
        if (json.at("schema_version") == project_schema_version) {
            static_cast<void>(decode_project(json));
            return;
        }
        auto const            project = decode_legacy_project(json);
        auto const            levels_root = project_path(root, project.levels_root);
        std::vector<fs::path> mounts;
        for (auto const& mount : project.descriptor.layout.content_roots) {
            mounts.push_back(project_path(root, mount));
        }
        auto catalog = assets::NativeAssetStore::load_scene_upgrade_catalog(root, project.descriptor.layout.content_roots);
        collect_legacy_levels(catalog, root, mounts, levels_root);
        auto const legacy = catalog_for(catalog);
        for (auto& [source, record] : catalog) {
            if (auto const* scene = record.get<assets::SceneAsset>()) {
                auto graph = convert_legacy_placements(scene->graph, legacy);
                record.payload = std::make_shared<assets::AssetPayload const>(assets::SceneAsset{std::move(graph)});
                record.deferred_payload.reset();
            }
        }
        auto const converted = catalog_for(catalog);
        if (auto const startup = project.descriptor.startup_scene; startup) {
            auto const* entry = converted.find(startup);
            if (entry && entry->kind() != assets::AssetKind::Scene) {
                throw std::invalid_argument("The startup identity belongs to a non-Scene asset.");
            }
        }
        std::vector<FileEdit> files;
        for (auto const& [source, record] : catalog) {
            if (record.kind() != assets::AssetKind::Scene) {
                continue;
            }
            auto const& previous = legacy.find(record.id)->get<assets::SceneAsset>()->graph;
            auto const& graph = record.get<assets::SceneAsset>()->graph;
            auto        upgraded = convert_legacy_selectors(graph, previous, legacy, converted);
            validate_authored_scene(upgraded, converted);
            auto const destination = scene_upgrade_destination(source, root, mounts, levels_root);
            if (!same_path(source, destination) && present(destination)) {
                throw std::runtime_error("The project destination already exists: " + path_text(destination));
            }
            upgrades.push_back({source, destination});
            auto rewritten = record;
            rewritten.payload = std::make_shared<assets::AssetPayload const>(assets::SceneAsset{std::move(upgraded)});
            files.push_back({source, destination, assets::encode_native_asset(rewritten, publish ? root : fs::path{})});
        }
        files.push_back({path, path, encode_project(project.descriptor)});
        check_edits(files);
        if (publish) {
            publish_files(root, files);
        }
    });
    return upgrades;
}
} // namespace tajs::scene
