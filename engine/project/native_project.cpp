#include "engine/project/native_project.h"
#include "engine/assets/engine_content.h"

#include "engine/platform/native_file_transaction.h"

#include "engine/scene/document_validation.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <iterator>
#include <cwchar>
#include <fstream>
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

std::string read_document(fs::path const& path) {
    constexpr auto size_limit = 256ULL * 1024U * 1024U;
    std::ifstream  input(path, std::ios::binary | std::ios::ate);
    auto const     end = input.tellg();
    if (end < 0 || static_cast<std::uint64_t>(end) > size_limit) {
        throw std::runtime_error("Cannot read native document: " + path.string());
    }
    std::string text(static_cast<std::size_t>(end), '\0');
    if (input.seekg(0).fail() || input.read(text.data(), static_cast<std::streamsize>(text.size())).fail() ||
        input.peek() != std::char_traits<char>::eof() || input.bad()) {
        throw std::runtime_error("Native document changed while reading: " + path.string());
    }
    return text;
}

bool contained_by(fs::path const& path, fs::path const& root) {
    return std::ranges::mismatch(root, path, [](fs::path const& left, fs::path const& right) {
               return _wcsicmp(left.c_str(), right.c_str()) == 0;
           }).in1 == root.end();
}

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

std::string path_string(fs::path const& path) {
    auto const text = path.generic_u8string();
    return {text.begin(), text.end()};
}

fs::path content_path(std::string const& text) {
    auto path = fs::path(std::u8string(text.begin(), text.end()));
    if (path.empty() || path.has_root_path() || std::ranges::any_of(path, [](auto const& part) {
            return part.empty() || part == L"." || part == L".." || part.native().find_first_of(L"<>:\"|?*") != std::wstring::npos;
        })) {
        throw std::invalid_argument("Content and Level roots must be relative project directories.");
    }
    auto const first = *path.begin();
    if (_wcsicmp(first.c_str(), L"Bulk") == 0 || _wcsicmp(first.c_str(), L"Sources") == 0 || _wcsnicmp(first.c_str(), L".tajs", 5U) == 0) {
        throw std::invalid_argument("Content roots must be separate from project storage and source management.");
    }
    return path.make_preferred();
}

void normalize_layout(ProjectContentLayout& layout) {
    if (layout.content_roots.empty()) {
        throw std::invalid_argument("Specify at least one project content root.");
    }
    for (auto& root : layout.content_roots) {
        root = content_path(path_string(root));
    }
    if (layout.levels_root.empty()) {
        layout.levels_root = layout.content_roots.front() / L"Levels";
    } else {
        layout.levels_root = content_path(path_string(layout.levels_root));
    }
}

NativeProjectDescriptor decode_project(std::string_view text) {
    auto const json = Json::parse(text);
    if (!json.at("schema_version").is_number_unsigned() ||
        (json.at("schema_version") != 1 && json.at("schema_version") != 2 && json.at("schema_version") != 3) ||
        json.at("kind") != "project") {
        throw std::runtime_error("Unsupported native project schema.");
    }
    auto const              startup = json.find(json.at("schema_version") == 3 ? "startup_scene" : "startup_level");
    NativeProjectDescriptor descriptor{
        .id = assets::parse_asset_id(json.at("id").get<std::string>()),
        .name = json.at("name").get<std::string>(),
        .startup_level =
            startup != json.end() && !startup->is_null() ? assets::parse_asset_id(startup->get<std::string>()) : assets::AssetId{},
        .render_settings = {},
        .layout = {},
        .scene_format = json.at("schema_version") == 3,
    };
    if (!descriptor.id || descriptor.name.find_first_not_of(" \t\r\n") == std::string::npos) {
        throw std::runtime_error("A project requires an identity and name.");
    }
    if (json.at("schema_version") == 1) {
        if (json.contains("render_settings")) {
            throw std::invalid_argument("Schema-one projects cannot contain schema-two render settings.");
        }
        auto const defaults = json.find("render_defaults");
        auto const profiles = json.find("quality_profiles");
        descriptor.render_settings.values =
            migrate_legacy_render_settings(defaults == json.end() ? "{}" : defaults->dump(),
                                           profiles == json.end() ? "{}" : profiles->dump(), json.value("quality_profile", ""));
    } else {
        if (json.contains("render_defaults") || json.contains("quality_profiles") || json.contains("quality_profile")) {
            throw std::invalid_argument("Schema-two projects contain concrete settings, not render layers.");
        }
        descriptor.render_settings.values = decode_render_settings(json.at("render_settings").dump());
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
    if (auto const levels = json.find("levels_root"); levels != json.end()) {
        descriptor.layout.levels_root = content_path(levels->get<std::string>());
    }
    normalize_layout(descriptor.layout);
    return descriptor;
}

void write_render_settings(Json& json, ProjectRenderSettings const& settings) {
    validate_project_render_settings(settings);
    if (json.value("schema_version", 0) < 2) {
        json["schema_version"] = 2;
    }
    static_cast<void>(json.erase("render_defaults"));
    static_cast<void>(json.erase("quality_profiles"));
    static_cast<void>(json.erase("quality_profile"));
    json["render_settings"] = Json::parse(encode_render_settings(settings.values));
    json["diagnostics_settings"] = Json::parse(encode_diagnostics_settings(settings.diagnostics));
}

std::string encode_project(NativeProjectDescriptor const& descriptor) {
    Json json{
        {"schema_version", descriptor.scene_format ? 3 : 2},
        {"kind", "project"},
        {"id", assets::asset_id_string(descriptor.id)},
        {"name", descriptor.name},
        {descriptor.scene_format ? "startup_scene" : "startup_level",
         descriptor.startup_level ? Json(assets::asset_id_string(descriptor.startup_level)) : Json(nullptr)},
    };
    write_render_settings(json, descriptor.render_settings);
    if (descriptor.layout.content_roots != std::vector<fs::path>{L"Content"}) {
        auto roots = Json::array();
        for (auto const& root : descriptor.layout.content_roots) {
            roots.push_back(path_string(root));
        }
        json["content_roots"] = std::move(roots);
    }
    if (descriptor.layout.levels_root != descriptor.layout.content_roots.front() / L"Levels") {
        json["levels_root"] = path_string(descriptor.layout.levels_root);
    }
    auto const text = json.dump(2) + '\n';
    static_cast<void>(decode_project(text));
    return text;
}

} // namespace

bool is_native_project(fs::path const& path) { return _wcsicmp(path.extension().c_str(), L".tproject") == 0; }
bool is_native_scene(fs::path const& path) { return _wcsicmp(path.extension().c_str(), L".tscene") == 0; }
bool is_native_level(fs::path const& path) { return _wcsicmp(path.extension().c_str(), L".tlevel") == 0 || is_native_scene(path); }

std::optional<fs::path> find_native_project(fs::path const& level) {
    auto directory = fs::weakly_canonical(fs::absolute(level)).parent_path();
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
        opened.contents = read_document(opened.path);
        opened.descriptor = decode_project(opened.contents);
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

fs::path NativeProject::levels_directory() const { return path_.parent_path() / descriptor_.layout.levels_root; }

std::vector<fs::path> NativeProject::content_mounts() const {
    std::vector<fs::path> roots;
    for (auto const& root : descriptor_.layout.content_roots) {
        roots.push_back(path_.parent_path() / root);
    }
    auto const default_root = levels_directory();
    if (std::ranges::none_of(roots, [&](auto const& root) { return contained_by(default_root, root); })) {
        static_cast<void>(std::erase_if(roots, [&](auto const& root) { return contained_by(root, default_root); }));
        roots.push_back(default_root);
    }
    return roots;
}

fs::path NativeProject::checked_content_path(fs::path const& path) const {
    auto const absolute = assets_.checked_project_path(path);
    if (std::ranges::none_of(content_mounts(), [&](auto const& root) { return contained_by(absolute, root); })) {
        throw std::invalid_argument("Choose a path inside a project content or Levels root.");
    }
    return absolute;
}

fs::path NativeProject::checked_level_path(fs::path const& path) const {
    auto const absolute = checked_content_path(fs::absolute(path));
    if (!is_native_level(absolute)) {
        throw std::invalid_argument("Choose a .tscene or .tlevel file inside a project content root.");
    }
    // Keep the requested filename spelling so a case-only rename reaches the file transaction.
    return absolute;
}

std::vector<NativeLevelEntry> NativeProject::levels() const {
    std::vector<NativeLevelEntry> result;
    assets_.with_read_lock([&] { result = levels_locked(); });
    return result;
}

std::vector<NativeLevelEntry> NativeProject::levels_locked() const {
    auto result = legacy_levels_locked();
    for (auto const& entry : assets_.entries()) {
        if (entry.metadata.scene_document) {
            if (std::ranges::any_of(result, [&](auto const& level) { return level.metadata.id == entry.metadata.id; })) {
                throw std::runtime_error("Duplicate authored Scene identity: " + path_string(entry.path));
            }
            auto const& metadata = entry.metadata;
            result.push_back({.metadata = {metadata.id, metadata.name, metadata.revision, metadata.dependencies, metadata.slot_references},
                              .path = entry.path});
        }
    }
    std::ranges::sort(result, {}, &NativeLevelEntry::path);
    return result;
}

std::vector<NativeLevelEntry> NativeProject::legacy_levels_locked() const {
    std::vector<NativeLevelEntry>                            result;
    auto const                                               roots = content_mounts();
    std::unordered_set<assets::AssetId, assets::AssetIdHash> ids;
    for (auto const& root : roots) {
        if (!fs::is_directory(root)) {
            continue;
        }
        if (fs::weakly_canonical(root) != root) {
            throw std::runtime_error("Level discovery roots must not traverse links or junctions.");
        }
        for (auto cursor = fs::recursive_directory_iterator(root); cursor != fs::recursive_directory_iterator{}; ++cursor) {
            auto const& entry = *cursor;
            if (entry.is_directory()) {
                if (fs::weakly_canonical(entry.path()) != entry.path()) {
                    cursor.disable_recursion_pending();
                }
                continue;
            }
            if (!entry.is_regular_file() || !is_native_level(entry.path()) || is_native_scene(entry.path())) {
                continue;
            }
            auto const path = checked_level_path(entry.path());
            auto       metadata = inspect_native_level(read_document(path));
            if (!ids.insert(metadata.id).second) {
                throw std::runtime_error("Duplicate native level identity: " + path.string());
            }
            result.push_back({.metadata = std::move(metadata), .path = path});
        }
    }
    return result;
}

std::optional<fs::path> NativeProject::find_startup_level() const {
    auto const entries = levels();
    auto const entry = std::ranges::find_if(entries, [&](auto const& level) { return level.metadata.id == descriptor_.startup_level; });
    return entry == entries.end() ? std::nullopt : std::optional(entry->path);
}

fs::path NativeProject::startup_level() const {
    if (auto path = find_startup_level()) {
        return std::move(*path);
    }
    throw std::runtime_error("The startup level could not be found in the project.");
}

RenderSettings NativeProject::effective_render_settings() const { return descriptor_.render_settings.values; }

project::NativeDocumentWrite NativeProject::settings_write(ProjectRenderSettings const& settings) const {
    auto json = Json::parse(descriptor_contents_);
    write_render_settings(json, settings);
    return {.path = path_, .expected_contents = descriptor_contents_, .contents = json.dump(2) + '\n'};
}

NativeLevelSnapshot NativeProject::read_level(fs::path const& source) const {
    auto        path = checked_level_path(source);
    std::string text;
    assets_.with_read_lock([&] { text = read_document(path); });
    auto level = [&] {
        if (is_native_scene(path)) {
            auto        record = assets::decode_native_asset(text, path_.parent_path());
            auto const* scene = record.get<assets::CompositionAsset>();
            if (!scene || !record.scene_document) {
                throw std::invalid_argument("Expected a native Scene document.");
            }
            return NativeLevel{record.id, std::move(record.name), record.revision, scene->graph};
        }
        return decode_native_level(text, path_.parent_path());
    }();
    return {.level = std::move(level), .path = std::move(path), .contents = std::move(text)};
}

void NativeProject::relocate_content_folder(fs::path const& source, fs::path const& destination,
                                            std::span<NativeLevelSnapshot const* const> opened_levels) {
    assets_.with_read_lock([&] {
        auto const from = checked_content_path(source);
        auto const to = checked_content_path(destination);
        if (from == to) {
            return;
        }
        auto const level_root = levels_directory();
        bool const external_level_root =
            std::ranges::none_of(assets_.content_roots_, [&](auto const& root) { return contained_by(level_root, root); });
        if (external_level_root && contained_by(level_root, from)) {
            throw std::invalid_argument("The configured Levels root cannot be moved with its folder.");
        }
        if (std::ranges::any_of(assets_.content_roots_, [&](auto const& root) { return contained_by(root, from); })) {
            throw std::invalid_argument("A project content root cannot be moved with its folder.");
        }
        bool const case_only = same_path(from, to);
        if (!case_only && contained_by(to, from)) {
            throw std::invalid_argument("A folder cannot be placed inside itself.");
        }
        if (!fs::is_directory(from) || !fs::is_directory(to.parent_path()) || (!case_only && present(to))) {
            throw std::invalid_argument("Choose an existing source folder and an unused name in an existing destination folder.");
        }
        if (read_document(path_) != descriptor_contents_) {
            throw std::invalid_argument("The project descriptor changed on disk. Reopen it before moving folders.");
        }
        for (auto const* level : opened_levels) {
            if (level != nullptr && path_after_folder_move(level->path, from, to) && read_document(level->path) != level->contents) {
                throw std::invalid_argument("A Level in the folder changed on disk. Reopen it before moving the folder.");
            }
        }
        auto locations = assets_.stage_folder_move(from, to);
        // One same-volume metadata operation publishes the whole tree without rewriting its files.
        move_file(from, to);
        assets_.accept_folder_move(locations);
    });
}

project::NativeDocumentWrite NativeProject::level_write(fs::path const& path, NativeLevel const& level,
                                                        NativeLevelSnapshot const* expected) const {
    auto destination = checked_level_path(path);
    if (is_native_scene(destination)) {
        throw std::invalid_argument("Save .tscene documents through the project's Scene catalog.");
    }
    if (expected != nullptr && (_wcsicmp(expected->path.c_str(), destination.c_str()) != 0 || level.id != expected->level.id ||
                                level.revision <= expected->level.revision)) {
        throw std::invalid_argument("A level update must keep its identity and advance its revision at the open path.");
    }
    return {.path = std::move(destination),
            .expected_contents = expected != nullptr ? std::optional(expected->contents) : std::nullopt,
            .contents = encode_native_level(level, path_.parent_path())};
}

struct NativeProject::DocumentBatch {
    struct LevelWrite {
        NativeLevel     level;
        fs::path        path;
        GraphReferences references;
    };

    std::vector<FileEdit>                  files;
    std::vector<LevelWrite>                levels;
    std::optional<NativeProjectDescriptor> descriptor;
    std::string                            descriptor_contents;
    bool                                   changes_level_set = false;
};

NativeProject::DocumentBatch NativeProject::stage_documents(std::span<project::NativeDocumentWrite const> writes) const {
    DocumentBatch batch;
    for (auto const& document : writes) {
        auto const destination = document.path.empty() ? fs::path{} : assets_.checked_project_path(document.path);
        auto const previous = !document.previous_path.empty() ? checked_level_path(assets_.checked_project_path(document.previous_path))
                              : document.expected_contents    ? destination
                                                              : fs::path{};
        if (is_native_scene(destination) || is_native_scene(previous)) {
            throw std::invalid_argument("Publish .tscene documents through the Scene catalog.");
        }
        if (!document.previous_path.empty()) {
            if (!document.expected_contents || (!destination.empty() && !is_native_level(destination))) {
                throw std::invalid_argument("Only a previously read .tlevel document can be moved or removed.");
            }
        } else if (!is_native_level(destination) && !is_native_project(destination)) {
            throw std::invalid_argument("A native document write requires a .tlevel or .tproject path.");
        }
        if (document.copy_source && (document.previous_path.empty() || destination.empty() || same_path(previous, destination))) {
            throw std::invalid_argument("A Level copy requires a separate source and destination.");
        }
        auto const& expected = document.expected_contents;
        if ((expected && (!present(previous) || read_document(previous) != *expected)) || (!expected && present(destination))) {
            throw std::runtime_error("The project document changed since editing began: " + path_string(expected ? previous : destination));
        }
        if (is_native_project(destination)) {
            if (!same_path(destination, path_) || batch.descriptor || (expected != std::nullopt && *expected != descriptor_contents_)) {
                throw std::invalid_argument("Only this project's open descriptor may be updated in its transaction.");
            }
            auto next = decode_project(document.contents);
            if (next.id != descriptor_.id || next.layout.content_roots != descriptor_.layout.content_roots ||
                next.layout.levels_root != descriptor_.layout.levels_root || next.scene_format != descriptor_.scene_format) {
                throw std::invalid_argument("Project publication must preserve the project identity and mounted roots.");
            }
            batch.changes_level_set |= next.startup_level != descriptor_.startup_level;
            batch.descriptor = std::move(next);
            batch.descriptor_contents = document.contents;
        } else if (!destination.empty()) {
            static_cast<void>(checked_level_path(destination));
            auto level = decode_native_level(document.contents, path_.parent_path());
            if (expected) {
                auto const source = inspect_native_level(*expected);
                bool const valid = document.copy_source ? level.id != source.id && level.revision == 1U
                                                        : level.id == source.id && level.revision > source.revision;
                if (!valid) {
                    throw std::invalid_argument(
                        "A Level update keeps its identity and advances its revision. A copy needs a new identity.");
                }
            }
            auto references = graph_references(level.document);
            if (!level.document.foliage.empty()) {
                references.dependencies = graph_asset_references(level.document);
            }
            batch.levels.push_back({.level = std::move(level), .path = destination, .references = std::move(references)});
            batch.changes_level_set |= !expected || document.copy_source;
        } else {
            batch.changes_level_set = true;
        }
        batch.files.push_back(
            {.previous = document.copy_source ? fs::path{} : previous, .destination = destination, .contents = document.contents});
    }
    return batch;
}

void NativeProject::validate_documents(DocumentBatch const& batch, std::span<assets::NativeAssetDelete const> deletions,
                                       assets::NativeAssetStore::StagedAssets const& staged, assets::AssetId startup,
                                       bool require_startup) const {
    std::unordered_map<assets::AssetId, assets::AssetRecord, assets::AssetIdHash> records;
    for (auto const& record : staged.records) {
        records.emplace(record.id, record);
    }
    auto const record_for = [&](assets::AssetId id) -> assets::AssetRecord const& {
        if (auto const found = records.find(id); found != records.end()) {
            return found->second;
        }
        if (std::ranges::contains(deletions, id, &assets::NativeAssetDelete::id)) {
            throw std::invalid_argument("The project document still references a deleted asset: " + assets::asset_id_string(id));
        }
        return records.emplace(id, assets_.defer_entry(assets_.require(id))).first->second;
    };
    auto const catalog_for = [&](std::vector<assets::AssetId> dependencies) {
        std::vector<assets::AssetRecord>                         closure;
        std::unordered_set<assets::AssetId, assets::AssetIdHash> loaded;
        for (std::size_t index = 0; index < dependencies.size(); ++index) {
            auto const id = dependencies[index];
            if (!assets::engine_asset(id) && loaded.insert(id).second) {
                auto const& record = record_for(id);
                closure.push_back(record);
                auto const references = record.dependencies();
                dependencies.insert(dependencies.end(), references.begin(), references.end());
            }
        }
        return assets::AssetDatabase::from_records(closure);
    };
    auto const validate_level = [&](NativeLevel const& level, std::vector<assets::AssetId> const& dependencies) {
        try {
            validate_authored_level(level.document, catalog_for(dependencies));
        } catch (std::invalid_argument const& error) {
            throw std::invalid_argument(std::format("Saved Level '{}' would become invalid. {}", level.name, error.what()));
        }
    };
    for (auto const& write : batch.levels) {
        validate_level(write.level, write.references.dependencies);
    }

    std::vector<assets::AssetId> pending;
    std::vector<assets::AssetId> compositions;
    for (auto const& record : staged.records) {
        if (record.kind() == assets::AssetKind::Composition) {
            compositions.push_back(record.id);
        }
        if (auto const* original = assets_.find(record.id);
            original != nullptr && asset_edit_affects_graph_validation(assets_.defer_entry(*original), record)) {
            pending.push_back(record.id);
        }
    }
    std::unordered_set<assets::AssetId, assets::AssetIdHash> affected;
    for (std::size_t index = 0; index < pending.size(); ++index) {
        if (auto const id = pending[index]; affected.insert(id).second) {
            if (assets_.require(id).metadata.kind == assets::AssetKind::Composition &&
                !std::ranges::contains(staged.records, id, &assets::AssetRecord::id) &&
                !std::ranges::contains(deletions, id, &assets::NativeAssetDelete::id)) {
                compositions.push_back(id);
            }
            auto const referrers = assets_.references_to(id);
            pending.insert(pending.end(), referrers.begin(), referrers.end());
        }
    }
    for (auto const id : compositions) {
        auto const& record = record_for(id);
        auto const& graph = record.get<assets::CompositionAsset>()->graph;
        try {
            validate_authored_level(graph, catalog_for(record.dependencies()));
        } catch (std::invalid_argument const& error) {
            throw std::invalid_argument(std::format("Saved Composition '{}' would become invalid. {}", record.name, error.what()));
        }
    }
    if (!batch.changes_level_set && !require_startup && deletions.empty() && affected.empty()) {
        return;
    }

    std::unordered_set<assets::AssetId, assets::AssetIdHash> ids;
    for (auto const& entry : legacy_levels_locked()) {
        // A transaction may preserve a stale reference, but it cannot remove an existing startup Level without a replacement.
        require_startup |= entry.metadata.id == startup;
        if (std::ranges::any_of(batch.files, [&](auto const& file) {
                return same_path(file.previous, entry.path) || same_path(file.destination, entry.path);
            })) {
            continue;
        }
        ids.insert(entry.metadata.id);
        for (auto const& deletion : deletions) {
            if (std::ranges::contains(entry.metadata.dependencies, deletion.id)) {
                throw std::runtime_error("An authored level refers to this asset: " + path_string(entry.path));
            }
        }
        for (auto const& reference : entry.metadata.mesh_slots) {
            if (std::ranges::contains(staged.removed_slots, std::pair{reference.mesh, reference.slot})) {
                throw std::invalid_argument(std::format("Material slot '{}' on mesh {} is missing for entity {} in {}.", reference.slot,
                                                        assets::asset_id_string(reference.mesh), reference.entity,
                                                        path_string(entry.path)));
            }
        }
        if (std::ranges::any_of(entry.metadata.dependencies, [&](auto id) { return affected.contains(id); })) {
            validate_level(decode_native_level(read_document(entry.path), path_.parent_path()), entry.metadata.dependencies);
        }
    }
    for (auto const& entry : assets_.entries()) {
        if (entry.metadata.scene_document && !std::ranges::contains(deletions, entry.metadata.id, &assets::NativeAssetDelete::id)) {
            if (!ids.insert(entry.metadata.id).second) {
                throw std::invalid_argument("Duplicate authored Scene identity: " + path_string(entry.path));
            }
        }
    }
    for (auto const& record : staged.records) {
        if (record.scene_document && !assets_.find(record.id) && !ids.insert(record.id).second) {
            throw std::invalid_argument("Duplicate authored Scene identity: " + assets::asset_id_string(record.id));
        }
    }
    if (batch.changes_level_set || require_startup || !deletions.empty()) {
        for (auto const& entry : batch.levels) {
            if (!ids.insert(entry.level.id).second) {
                throw std::invalid_argument("The transaction would duplicate a native Level identity: " + path_string(entry.path));
            }
        }
        if (startup && (require_startup || std::ranges::contains(deletions, startup, &assets::NativeAssetDelete::id)) &&
            !ids.contains(startup)) {
            throw std::invalid_argument("Choose a saved Level as the startup Level.");
        }
    }
}

void NativeProject::write(std::span<assets::NativeAssetWrite const> writes, std::span<project::NativeDocumentWrite const> documents,
                          std::span<assets::NativeAssetDelete const> deletions) {
    if (writes.empty() && documents.empty() && deletions.empty()) {
        return;
    }
    assets_.with_read_lock([&] {
        bool const creating = descriptor_contents_.empty();
        auto const root = path_.parent_path();
        if (creating && descriptor_in(root)) {
            throw std::runtime_error("The directory already contains a native project.");
        }
        auto const on_disk = creating ? descriptor_ : decode_project(read_document(path_));
        if (on_disk.id != descriptor_.id || on_disk.layout.content_roots != descriptor_.layout.content_roots ||
            on_disk.layout.levels_root != descriptor_.layout.levels_root || on_disk.scene_format != descriptor_.scene_format) {
            throw std::runtime_error(
                "The project identity, content roots, or Scene format changed on disk. Reopen the project before editing.");
        }

        assets_.refresh_for_write(writes, deletions);
        auto                                                            batch = stage_documents(documents);
        std::vector<assets::NativeAssetStore::StagedDocumentReferences> references;
        references.reserve(batch.levels.size());
        for (auto const& entry : batch.levels) {
            references.push_back({entry.path, entry.references});
        }
        auto       staged = assets_.stage(writes, deletions, references);
        auto const startup = batch.descriptor ? batch.descriptor->startup_level : on_disk.startup_level;
        validate_documents(batch, deletions, staged, startup, creating || startup != on_disk.startup_level);
        std::ranges::move(batch.files, std::back_inserter(staged.files));
        check_edits(staged.files);
        assets_.encode(staged);
        publish_files(root, staged.files);
        assets_.accept(staged, deletions);
        if (batch.descriptor) {
            static_assert(std::is_nothrow_move_assignable_v<NativeProjectDescriptor>);
            descriptor_ = std::move(*batch.descriptor);
            descriptor_contents_ = std::move(batch.descriptor_contents);
        }
    });
}

void NativeProject::set_startup_level(assets::AssetId id) {
    if (id == descriptor_.startup_level) {
        assets_.with_read_lock([&] {
            if (read_document(path_) != descriptor_contents_) {
                throw std::runtime_error("The project document changed since editing began: " + path_string(path_));
            }
            if (!id) {
                return;
            }
            auto const entries = levels_locked();
            if (std::ranges::none_of(entries, [&](auto const& entry) { return entry.metadata.id == id; })) {
                throw std::invalid_argument("Choose a saved Level as the startup Level.");
            }
        });
        return;
    }
    auto json = Json::parse(descriptor_contents_);
    json[descriptor_.scene_format ? "startup_scene" : "startup_level"] = id ? Json(assets::asset_id_string(id)) : Json(nullptr);
    auto const descriptor =
        project::NativeDocumentWrite{.path = path_, .expected_contents = descriptor_contents_, .contents = json.dump(2) + '\n'};
    write({}, std::span(&descriptor, 1U));
}

void NativeProject::delete_level(NativeLevelSnapshot const& source, assets::AssetId replacement) {
    bool const scene_file = is_native_scene(source.path);
    auto const saved = [&] {
        if (scene_file) {
            auto const metadata = assets::inspect_native_asset(source.contents);
            return NativeLevelMetadata{metadata.id, metadata.name, metadata.revision};
        }
        return inspect_native_level(source.contents);
    }();
    auto const id = saved.id;
    if (id != source.level.id || saved.revision != source.level.revision) {
        throw std::invalid_argument("Use the saved Level snapshot when removing a document.");
    }
    bool const deleting_startup = id == descriptor_.startup_level;
    if (deleting_startup && (!replacement || replacement == id)) {
        throw std::invalid_argument("Choose a replacement before deleting the startup Level.");
    }
    if (!deleting_startup && replacement) {
        throw std::invalid_argument("A startup replacement applies only when deleting the startup Level.");
    }

    auto next = descriptor_contents_;
    if (deleting_startup) {
        auto json = Json::parse(next);
        json[descriptor_.scene_format ? "startup_scene" : "startup_level"] = assets::asset_id_string(replacement);
        next = json.dump(2) + '\n';
    }
    if (scene_file) {
        auto const descriptor =
            project::NativeDocumentWrite{.path = path_, .expected_contents = descriptor_contents_, .contents = std::move(next)};
        auto const deletion = assets::NativeAssetDelete{id, source.level.revision};
        write({}, std::span(&descriptor, 1U), std::span(&deletion, 1U));
        return;
    }
    std::array writes{
        project::NativeDocumentWrite{.path = path_, .expected_contents = descriptor_contents_, .contents = std::move(next)},
        project::NativeDocumentWrite{
            .path = {}, .expected_contents = source.contents, .contents = {}, .previous_path = checked_level_path(source.path)}};
    write({}, writes);
}

std::vector<SceneUpgrade> NativeProject::upgrade_scenes(bool publish) {
    std::vector<SceneUpgrade> upgrades;
    assets_.with_read_lock([&] {
        if (read_document(path_) != descriptor_contents_) {
            throw std::runtime_error("The project changed on disk. Reopen it before upgrading Scenes.");
        }
        assets_.rebuild();
        auto const root = path_.parent_path();
        // Take copies while the catalog owns its deferred records.
        auto const                       catalog = assets_.load_catalog();
        std::vector<assets::AssetRecord> merged(catalog.records().begin(), catalog.records().end());
        std::vector<FileEdit>            files;
        auto const                       stage = [&](fs::path const& path, assets::AssetRecord const& record) {
            auto destination = path;
            if (std::ranges::none_of(assets_.content_roots_, [&](auto const& content) { return contained_by(path, content); })) {
                destination = root / descriptor_.layout.content_roots.front() / L"Scenes" / *relative_to(path, levels_directory());
            }
            destination.replace_extension(L".tscene");
            destination = assets_.asset_path(destination);
            upgrades.push_back({path, destination});
            files.push_back({path, destination, assets::encode_native_asset(record, root, true)});
        };
        for (auto const& entry : assets_.entries()) {
            if (entry.metadata.kind == assets::AssetKind::Composition && !entry.metadata.scene_document) {
                stage(entry.path, assets_.load(entry.metadata.id));
            }
        }
        for (auto const& entry : legacy_levels_locked()) {
            auto level = decode_native_level(read_document(entry.path), root);
            if (catalog.find(level.id)) {
                throw std::invalid_argument("Duplicate authored Scene identity: " + assets::asset_id_string(level.id));
            }
            merged.push_back({.id = level.id,
                              .name = std::move(level.name),
                              .folder = {},
                              .source = {},
                              .source_key = {},
                              .revision = level.revision,
                              .payload = std::make_shared<assets::AssetPayload const>(assets::CompositionAsset{std::move(level.document)}),
                              .import_provenance = {}});
            stage(entry.path, merged.back());
        }
        if (files.empty() && descriptor_.scene_format) {
            return;
        }
        auto const  validated = assets::AssetDatabase::from_records(merged);
        auto const* startup = validated.find(descriptor_.startup_level);
        if (descriptor_.startup_level && (!startup || startup->kind() != assets::AssetKind::Composition)) {
            throw std::invalid_argument("The project's startup Scene is missing.");
        }
        for (auto const& record : validated.records()) {
            if (record.kind() == assets::AssetKind::Composition) {
                validate_authored_level(record.get<assets::CompositionAsset>()->graph, validated);
            }
        }
        auto next = descriptor_;
        next.scene_format = true;
        auto descriptor_contents = encode_project(next);
        files.push_back({path_, path_, descriptor_contents});
        check_edits(files);
        if (publish) {
            publish_files(root, files);
            descriptor_ = std::move(next);
            descriptor_contents_ = std::move(descriptor_contents);
            assets_.rebuild();
        }
    });
    return upgrades;
}

std::pair<std::unique_ptr<NativeProject>, NativeLevelSnapshot> NativeProject::create(fs::path const& destination, std::string name,
                                                                                     NativeLevel                  level,
                                                                                     assets::AssetDatabase const& database,
                                                                                     ProjectContentLayout layout, bool scene_format) {
    normalize_layout(layout);
    if (!level.id) {
        level.id = assets::new_asset_id();
    }
    level.revision = 1U;
    std::vector<assets::NativeAssetWrite> writes;
    for (auto const& asset : database.records()) {
        writes.push_back({.record = asset, .expected_revision = std::nullopt, .path = {}});
    }
    auto const path = fs::weakly_canonical(fs::absolute(destination));
    if (!is_native_project(path)) {
        throw std::invalid_argument("Use a .tproject descriptor for the new project.");
    }
    static_cast<void>(fs::create_directories(path.parent_path()));
    auto           level_path = scene_format ? path.parent_path() / layout.content_roots.front() / L"Scenes/Main.tscene"
                                             : path.parent_path() / layout.levels_root / L"Main.tlevel";
    OpenDescriptor opened{.path = path,
                          .descriptor = {.id = assets::new_asset_id(),
                                         .name = std::move(name),
                                         .startup_level = level.id,
                                         .render_settings = {},
                                         .layout = std::move(layout),
                                         .scene_format = scene_format},
                          .contents = {}};
    auto           project = std::unique_ptr<NativeProject>(new NativeProject(std::move(opened)));
    if (scene_format) {
        assets::AssetRecord startup{.id = level.id,
                                    .name = level.name,
                                    .folder = {},
                                    .source = {},
                                    .source_key = {},
                                    .revision = level.revision,
                                    .payload = std::make_shared<assets::AssetPayload const>(assets::CompositionAsset{level.document}),
                                    .import_provenance = {},
                                    .scene_document = true};
        writes.push_back({.record = std::move(startup), .expected_revision = {}, .path = level_path});
        auto const descriptor = project::NativeDocumentWrite{
            .path = path, .expected_contents = std::nullopt, .contents = encode_project(project->descriptor())};
        project->write(writes, std::span(&descriptor, 1));
        auto snapshot = project->read_level(level_path);
        return {std::move(project), std::move(snapshot)};
    }
    std::array documents{
        project::NativeDocumentWrite{
            .path = level_path, .expected_contents = std::nullopt, .contents = encode_native_level(level, path.parent_path())},
        project::NativeDocumentWrite{.path = path, .expected_contents = std::nullopt, .contents = encode_project(project->descriptor())}};
    project->write(writes, documents);
    return {std::move(project), NativeLevelSnapshot{std::move(level), std::move(level_path), std::move(documents.front().contents)}};
}

void create_native_project(fs::path const& destination, std::string name, ProjectContentLayout layout) {
    NativeProject::create(destination, std::move(name), {.name = "Main", .document = create_default_level()}, {}, std::move(layout));
}

void create_native_scene_project(fs::path const& destination, std::string name) {
    NativeProject::create(destination, std::move(name), {.name = "Main", .document = create_default_level()}, {}, {}, true);
}

void create_native_project(fs::path const& destination, std::string name, NativeLevel level, assets::AssetDatabase const& database) {
    NativeProject::create(destination, std::move(name), std::move(level), database, {});
}

OpenedLevel open_level(fs::path const& source) {
    if (!is_native_project(source) && !is_native_level(source)) {
        throw std::invalid_argument("Open a .tproject or .tlevel document.");
    }
    auto const descriptor = is_native_project(source) ? std::optional(source) : find_native_project(source);
    if (!descriptor.has_value()) {
        auto document = [&] {
            auto const contents = read_document(source);
            if (is_native_scene(source)) {
                auto const record = assets::decode_native_asset(contents, source.parent_path());
                if (!record.scene_document) {
                    throw std::invalid_argument("Expected a native Scene document.");
                }
                return record.get<assets::CompositionAsset>()->graph;
            }
            return decode_native_level(contents, source.parent_path()).document;
        }();
        if (std::ranges::any_of(graph_asset_references(document), [](auto id) { return !assets::engine_asset(id); })) {
            throw std::runtime_error("This level needs its owning .tproject.");
        }
        return {.document = std::move(document), .assets = {}};
    }
    NativeProject project(*descriptor);
    OpenedLevel   opened;
    opened.render_settings = project.effective_render_settings();
    project.assets_.with_read_lock([&] {
        project.assets_.rebuild();
        opened.document = project.read_level(is_native_project(source) ? project.startup_level() : source).level.document;
        auto const references = graph_asset_references(opened.document);
        opened.assets = assets::AssetDatabase::from_records(project.asset_store().load_closure(references));
    });
    return opened;
}
} // namespace tajs::scene
