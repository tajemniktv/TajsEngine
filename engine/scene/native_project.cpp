#include "engine/scene/native_project.h"

#include "engine/scene/components.h"
#include "engine/scene/level_migration.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cwchar>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <unordered_set>

namespace tajs::scene {
namespace {

using Json = nlohmann::json;
namespace fs = std::filesystem;

std::string read_document(const fs::path &path) {
    constexpr auto size_limit = 256ull * 1024 * 1024;
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    const auto end = input.tellg();
    if (end < 0 || static_cast<std::uint64_t>(end) > size_limit) {
        throw std::runtime_error("Cannot read native document: " + path.string());
    }
    std::string text(static_cast<std::size_t>(end), '\0');
    input.seekg(0);
    if (!input.read(text.data(), static_cast<std::streamsize>(text.size())) ||
        input.peek() != std::char_traits<char>::eof()) {
        throw std::runtime_error("Native document changed while reading: " + path.string());
    }
    return text;
}

bool contained_by(const fs::path &path, const fs::path &root) {
    return std::ranges::mismatch(root, path, [](const fs::path &left, const fs::path &right) {
        return _wcsicmp(left.c_str(), right.c_str()) == 0;
    }).in1 == root.end();
}

fs::path checked_level_path(const fs::path &path, const fs::path &root) {
    const auto absolute = fs::weakly_canonical(fs::absolute(path));
    if (!is_native_level(absolute) || !contained_by(absolute, root)) {
        throw std::invalid_argument("A native level must be a .tlevel file inside the project's Levels directory.");
    }
    return absolute;
}

std::optional<fs::path> descriptor_in(const fs::path &directory) {
    if (!fs::is_directory(directory)) return std::nullopt;
    std::optional<fs::path> found;
    for (const auto &entry : fs::directory_iterator(directory)) {
        if (!entry.is_regular_file() || !is_native_project(entry.path())) continue;
        if (found) throw std::runtime_error("More than one .tproject descriptor in a project directory.");
        found = entry.path();
    }
    return found;
}

NativeProjectDescriptor decode_project(std::string_view text) {
    const auto json = Json::parse(text);
    if (json.at("schema_version") != 1 || json.at("kind") != "project") {
        throw std::runtime_error("Unsupported native project schema.");
    }
    NativeProjectDescriptor descriptor{
        assets::parse_asset_id(json.at("id").get<std::string>()),
        json.at("name").get<std::string>(),
        assets::parse_asset_id(json.at("startup_level").get<std::string>()),
    };
    if (!descriptor.id || !descriptor.startup_level || descriptor.name.find_first_not_of(" \t\r\n") == std::string::npos) {
        throw std::runtime_error("A project requires an identity, name, and startup level.");
    }
    if (const auto defaults = json.find("render_defaults"); defaults != json.end()) {
        descriptor.render_defaults = decode_render_settings(defaults->dump());
    }
    if (const auto profiles = json.find("quality_profiles"); profiles != json.end()) {
        if (!profiles->is_object()) throw std::runtime_error("Project quality profiles must be an object.");
        for (const auto &[name, settings] : profiles->items()) {
            if (name.empty()) throw std::runtime_error("A quality profile needs a name.");
            descriptor.quality_profiles.emplace(name, decode_render_settings(settings.dump()));
        }
    }
    descriptor.quality_profile = json.value("quality_profile", "");
    if (!descriptor.quality_profile.empty() && !descriptor.quality_profiles.contains(descriptor.quality_profile)) {
        throw std::runtime_error("The project's selected quality profile does not exist.");
    }
    return descriptor;
}

std::string encode_project(const NativeProjectDescriptor &descriptor) {
    Json json{
        {"schema_version", 1},
        {"kind", "project"},
        {"id", assets::asset_id_string(descriptor.id)},
        {"name", descriptor.name},
        {"startup_level", assets::asset_id_string(descriptor.startup_level)},
    };
    if (descriptor.render_defaults.fields.any()) {
        json["render_defaults"] = Json::parse(encode_render_settings(descriptor.render_defaults));
    }
    for (const auto &[name, settings] : descriptor.quality_profiles) {
        json["quality_profiles"][name] = Json::parse(encode_render_settings(settings));
    }
    if (!descriptor.quality_profile.empty()) json["quality_profile"] = descriptor.quality_profile;
    const auto text = json.dump(2) + '\n';
    static_cast<void>(decode_project(text));
    return text;
}

std::string utf8_stem(const fs::path &path) {
    const auto name = path.stem().u8string();
    return {name.begin(), name.end()};
}

void publish_new_project(const fs::path &output, const NativeProjectDescriptor &descriptor,
                         std::span<const assets::NativeAssetWrite> asset_writes,
                         std::vector<assets::NativeDocumentWrite> documents) {
    const auto path = fs::weakly_canonical(fs::absolute(output));
    if (!is_native_project(path)) throw std::invalid_argument("Use a .tproject descriptor for the new project.");
    fs::create_directories(path.parent_path());
    if (descriptor_in(path.parent_path())) throw std::runtime_error("The directory already contains a native project.");
    assets::NativeAssetStore store(path.parent_path(), {L"Content"});
    documents.push_back({path, std::nullopt, encode_project(descriptor)});
    store.write(asset_writes, documents);
}

} // namespace

bool is_native_project(const fs::path &path) { return _wcsicmp(path.extension().c_str(), L".tproject") == 0; }
bool is_native_level(const fs::path &path) { return _wcsicmp(path.extension().c_str(), L".tlevel") == 0; }

std::optional<fs::path> find_native_project(const fs::path &level) {
    auto directory = fs::weakly_canonical(fs::absolute(level)).parent_path();
    for (;;) {
        if (auto descriptor = descriptor_in(directory)) return descriptor;
        if (directory == directory.root_path()) return std::nullopt;
        directory = directory.parent_path();
    }
}

NativeProject::NativeProject(const fs::path &descriptor_path)
    : path_(fs::weakly_canonical(fs::absolute(descriptor_path))), assets_(path_.parent_path(), {L"Content"}) {
    if (!is_native_project(path_)) throw std::invalid_argument("Expected a .tproject descriptor.");
    assets_.with_read_lock([&] { descriptor_ = decode_project(read_document(path_)); });
}

fs::path NativeProject::levels_directory() const { return path_.parent_path() / L"Levels"; }

std::vector<NativeLevelEntry> NativeProject::levels() const {
    const auto root = levels_directory();
    std::vector<NativeLevelEntry> result;
    assets_.with_read_lock([&] {
        if (!fs::is_directory(root)) return;
        if (fs::weakly_canonical(root) != root) throw std::runtime_error("The Levels directory must be inside the project.");
        std::unordered_set<assets::AssetId, assets::AssetIdHash> ids;
        for (auto cursor = fs::recursive_directory_iterator(root); cursor != fs::recursive_directory_iterator{}; ++cursor) {
            const auto &entry = *cursor;
            if (entry.is_directory()) {
                if (fs::weakly_canonical(entry.path()) != entry.path()) cursor.disable_recursion_pending();
                continue;
            }
            if (!entry.is_regular_file() || !is_native_level(entry.path())) continue;
            const auto path = checked_level_path(entry.path(), root);
            auto metadata = inspect_native_level(read_document(path));
            if (!ids.insert(metadata.id).second) throw std::runtime_error("Duplicate native level identity: " + path.string());
            result.push_back({std::move(metadata), path});
        }
    });
    std::ranges::sort(result, {}, &NativeLevelEntry::path);
    return result;
}

fs::path NativeProject::startup_level() const {
    const auto entries = levels();
    const auto entry = std::ranges::find_if(entries, [&](const auto &level) {
        return level.metadata.id == descriptor_.startup_level;
    });
    if (entry == entries.end()) throw std::runtime_error("The startup level could not be found in the project.");
    return entry->path;
}

RenderSettings NativeProject::level_render_defaults() const {
    auto settings = apply_render_settings_layer({}, descriptor_.render_defaults);
    if (!descriptor_.quality_profile.empty()) {
        settings = apply_render_settings_layer(settings, descriptor_.quality_profiles.at(descriptor_.quality_profile));
    }
    return settings;
}

NativeLevelSnapshot NativeProject::read_level(const fs::path &source) const {
    auto path = checked_level_path(source, levels_directory());
    std::string text;
    assets_.with_read_lock([&] { text = read_document(path); });
    auto level = decode_native_level(text);
    level.document.render_settings = apply_render_settings_layer(level_render_defaults(),
        {level.document.render_settings, level.document.render_overrides.value_or(~RenderSettingMask{})});
    validate_scene_metadata(level.document);
    return {std::move(level), std::move(path), std::move(text)};
}

assets::NativeDocumentWrite NativeProject::level_write(const fs::path &path, const NativeLevel &level,
                                                      const NativeLevelSnapshot *expected) const {
    auto destination = checked_level_path(path, levels_directory());
    if (expected && (expected->path != destination || level.id != expected->level.id ||
                     level.revision <= expected->level.revision)) {
        throw std::invalid_argument("A level update must keep its identity and advance its revision at the open path.");
    }
    return {std::move(destination), expected ? std::optional(expected->contents) : std::nullopt,
            encode_native_level(level), scene_asset_references(level.document)};
}

void NativeProject::check_level_references(assets::AssetId asset) const {
    for (const auto &entry : levels()) {
        if (std::ranges::find(entry.metadata.dependencies, asset) != entry.metadata.dependencies.end()) {
            throw std::runtime_error("An authored level refers to this asset: " + entry.path.string());
        }
    }
}

void create_native_project(const fs::path &destination, std::string name) {
    NativeLevel level{assets::new_asset_id(), "Main", 1, {}};
    level.document.render_overrides = RenderSettingMask{};
    assets::AssetDatabase database;
    migrate_level_entities(level.document, database);
    publish_new_project(destination, {assets::new_asset_id(), std::move(name), level.id}, {},
                        {{L"Levels/Main.tlevel", std::nullopt, encode_native_level(level)}});
}

void write_new_native_project(const fs::path &destination, const NativeProjectDescriptor &descriptor,
                              std::span<const assets::NativeAssetWrite> asset_writes,
                              std::vector<assets::NativeDocumentWrite> documents) {
    publish_new_project(destination, descriptor, asset_writes, std::move(documents));
}

namespace {

void migrate_project_compositions(assets::AssetDatabase &database) {
    std::vector<assets::AssetId> ids;
    for (const auto &record : database.records()) {
        if (record.get<assets::PrefabAsset>()) ids.push_back(record.id);
    }
    for (const auto id : ids) {
        auto composition = *database.find(id)->get<assets::PrefabAsset>();
        const auto first = composition.scene.find_first_not_of(" \t\r\n");
        const bool native = first != std::string::npos && composition.scene[first] == '{';
        auto document = native ? decode_native_graph(composition.scene) : decode_legacy_composition(composition.scene);
        const auto before = native ? encode_native_graph(document) : std::string{};
        migrate_composition_entities(document, database);
        auto graph = encode_native_graph(document);
        if (graph != before) {
            composition.scene = std::move(graph);
            composition.references = scene_asset_references(document);
            database.replace(id, std::move(composition));
        }
    }
}

} // namespace

void migrate_legacy_project(const fs::path &source, const fs::path &destination) {
    const auto legacy = read_project(source);
    auto database = legacy.native_database.empty() ? assets::AssetDatabase{} : assets::load_asset_database(legacy.native_database);
    migrate_project_compositions(database);
    NativeProjectDescriptor descriptor{assets::new_asset_id(), legacy.name, {}};
    std::vector<assets::NativeDocumentWrite> levels;
    for (const auto &path : legacy.scenes) {
        auto document = legacy.native_database.empty() ? read_scene(path) : read_scene(path, database);
        migrate_level_entities(document, database);
        NativeLevel level{assets::new_asset_id(), utf8_stem(path), 1, std::move(document)};
        if (path == legacy.startup_scene) descriptor.startup_level = level.id;
        auto filename = path.filename();
        filename.replace_extension(L".tlevel");
        levels.push_back({fs::path(L"Levels") / filename, std::nullopt,
                          encode_native_level(level), scene_asset_references(level.document)});
    }
    std::vector<assets::NativeAssetWrite> asset_writes;
    for (const auto &record : database.records()) asset_writes.push_back({record, std::nullopt, {}});
    publish_new_project(destination, descriptor, asset_writes, std::move(levels));
}

void consolidate_native_project(const fs::path &source) {
    NativeProject project(source);
    auto &store = project.asset_store();
    std::vector<assets::AssetRecord> records;
    std::vector<NativeLevelSnapshot> snapshots;
    store.with_read_lock([&] {
        for (const auto &entry : store.entries()) records.push_back(store.load(entry.metadata.id));
        for (const auto &entry : project.levels()) snapshots.push_back(project.read_level(entry.path));
    });
    const auto saved = assets::AssetDatabase::from_records(records);
    auto database = saved;
    migrate_project_compositions(database);
    std::vector<assets::NativeDocumentWrite> level_writes;
    for (const auto &snapshot : snapshots) {
        auto level = snapshot.level;
        const auto before = encode_native_level(level);
        migrate_level_entities(level.document, database);
        if (encode_native_level(level) == before) continue;
        if (level.revision == std::numeric_limits<std::uint64_t>::max()) throw std::overflow_error("Native level revision exhausted.");
        ++level.revision;
        level_writes.push_back(project.level_write(snapshot.path, level, &snapshot));
    }
    std::vector<assets::NativeAssetWrite> asset_writes;
    for (const auto &record : database.records()) {
        const auto *original = saved.find(record.id);
        if (original && original->revision == record.revision) continue;
        asset_writes.push_back({record, original ? std::optional(original->revision) : std::nullopt, {}});
    }
    store.write(asset_writes, level_writes);
}

SceneDocument read_native_scene(const fs::path &source) {
    const auto descriptor = is_native_project(source) ? std::optional(source) : find_native_project(source);
    if (!descriptor) {
        auto document = decode_native_level(read_document(source)).document;
        if (!scene_asset_references(document).empty()) throw std::runtime_error("This level needs its owning .tproject.");
        return document;
    }
    NativeProject project(*descriptor);
    SceneDocument document;
    project.asset_store().with_read_lock([&] {
        project.asset_store().rebuild();
        document = project.read_level(is_native_project(source) ? project.startup_level() : source).level.document;
        const auto references = scene_asset_references(document);
        const auto database = assets::AssetDatabase::from_records(project.asset_store().load_closure(references));
        resolve_scene_assets(document, database);
    });
    return document;
}

} // namespace tajs::scene
