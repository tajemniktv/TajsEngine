#include "engine/scene/native_project.h"

#include "engine/scene/components.h"
#include "engine/assets/native_import.h"
#include "engine/scene/evaluated_world.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cwchar>
#include <cmath>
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
        throw std::invalid_argument("A level must be a .tlevel file inside the project's Content/Levels directory.");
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
        descriptor.render_settings.defaults = decode_render_settings(defaults->dump());
    }
    if (const auto profiles = json.find("quality_profiles"); profiles != json.end()) {
        if (!profiles->is_object()) throw std::runtime_error("Project quality profiles must be an object.");
        for (const auto &[name, settings] : profiles->items()) {
            descriptor.render_settings.profiles.emplace(name, decode_render_settings(settings.dump()));
        }
    }
    descriptor.render_settings.selected_profile = json.value("quality_profile", "");
    validate_project_render_settings(descriptor.render_settings);
    return descriptor;
}

void write_render_settings(Json &json, const ProjectRenderSettings &settings) {
    validate_project_render_settings(settings);
    json.erase("render_defaults");
    json.erase("quality_profiles");
    json.erase("quality_profile");
    if (settings.defaults.fields.any()) {
        json["render_defaults"] = Json::parse(encode_render_settings(settings.defaults));
    }
    for (const auto &[name, layer] : settings.profiles) {
        json["quality_profiles"][name] = Json::parse(encode_render_settings(layer));
    }
    if (!settings.selected_profile.empty()) json["quality_profile"] = settings.selected_profile;
}

std::string encode_project(const NativeProjectDescriptor &descriptor) {
    Json json{
        {"schema_version", 1},
        {"kind", "project"},
        {"id", assets::asset_id_string(descriptor.id)},
        {"name", descriptor.name},
        {"startup_level", assets::asset_id_string(descriptor.startup_level)},
    };
    write_render_settings(json, descriptor.render_settings);
    const auto text = json.dump(2) + '\n';
    static_cast<void>(decode_project(text));
    return text;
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
    assets_.with_read_lock([&] {
        descriptor_contents_ = read_document(path_);
        descriptor_ = decode_project(descriptor_contents_);
    });
}

fs::path NativeProject::levels_directory() const { return path_.parent_path() / native_levels_path; }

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
    return resolve_render_settings(descriptor_.render_settings).values;
}

assets::NativeDocumentWrite NativeProject::settings_write(const ProjectRenderSettings &settings) const {
    auto json = Json::parse(descriptor_contents_);
    write_render_settings(json, settings);
    return {path_, descriptor_contents_, json.dump(2) + '\n'};
}

void NativeProject::accept_settings_write(ProjectRenderSettings settings, std::string contents) {
    descriptor_.render_settings = std::move(settings);
    descriptor_contents_ = std::move(contents);
}

NativeLevelSnapshot NativeProject::read_level(const fs::path &source) const {
    auto path = checked_level_path(source, levels_directory());
    std::string text;
    assets_.with_read_lock([&] { text = read_document(path); });
    auto level = decode_native_level(text);
    inherit_level_render_settings(level.document, descriptor_.render_settings);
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
            encode_native_level(level)};
}

void NativeProject::check_level_references(assets::AssetId asset, const fs::path &ignored_level) const {
    for (const auto &entry : levels()) {
        if (entry.path != ignored_level && std::ranges::contains(entry.metadata.dependencies, asset)) {
            throw std::runtime_error("An authored level refers to this asset: " + entry.path.string());
        }
    }
}

void create_native_project(const fs::path &destination, std::string name) {
    create_native_project(destination, std::move(name), {.name = "Main", .document = create_default_level()}, {});
}

void create_native_project(const fs::path &destination, std::string name, NativeLevel level,
                           const assets::AssetDatabase &database) {
    level.id = assets::new_asset_id();
    level.revision = 1;
    std::vector<assets::NativeAssetWrite> writes;
    for (const auto &asset : database.records()) writes.push_back({asset, std::nullopt, {}});
    publish_new_project(destination, {assets::new_asset_id(), std::move(name), level.id}, writes,
                        {{fs::path(native_levels_path) / L"Main.tlevel", std::nullopt, encode_native_level(level)}});
}

namespace {

OpenedLevel open_source_model(const fs::path &source) {
    using namespace DirectX;
    OpenedLevel opened{create_default_level(), {}};
    const auto blueprint = assets::import_gltf_composition(opened.assets, source, assets::load_gltf(source));
    const auto &composition = *opened.assets.find(blueprint)->get<assets::CompositionAsset>();
    instantiate_composition(opened.document, composition, opened.assets);
    const auto world = evaluate_world(opened.document, opened.assets);
    if (world.sections.empty()) throw std::runtime_error("The selected glTF has no mesh placements.");
    const auto minimum = XMLoadFloat3(&world.bounds.min);
    const auto maximum = XMLoadFloat3(&world.bounds.max);
    const auto center = minimum * 0.5f + maximum * 0.5f;
    XMFLOAT3 half_extent;
    XMStoreFloat3(&half_extent, maximum * 0.5f - minimum * 0.5f);
    const double radius = std::hypot(static_cast<double>(half_extent.x), static_cast<double>(half_extent.y),
                                     static_cast<double>(half_extent.z));
    const double distance = radius > 0 ? radius * 2.65 : 0.25;
    const double far = distance + radius * 2;
    if (!std::isfinite(far) || far > std::numeric_limits<float>::max()) {
        throw std::runtime_error("The glTF is too large to frame.");
    }
    const auto camera_offset = XMVector3Normalize(XMVectorSet(-0.28f, 0.18f, -1, 0));
    auto &camera = *authored_camera(opened.document);
    XMFLOAT3 position;
    XMStoreFloat3(&position, center + camera_offset * static_cast<float>(distance));
    set_world_position(opened.document, opened.document.active_camera, position);
    if (distance < 0.25 || far > Camera::far_clip) {
        camera.near_distance_m = static_cast<float>(
            std::max(static_cast<double>(std::numeric_limits<float>::min()), distance * 0.001));
        camera.far_distance_m = static_cast<float>(far);
        validate_camera_clip(camera);
    }
    XMFLOAT3 direction;
    XMStoreFloat3(&direction, -camera_offset);
    camera.turn(std::atan2(direction.x, direction.z), std::asin(std::clamp(direction.y, -1.0f, 1.0f)));
    return opened;
}

} // namespace

OpenedLevel open_level(const fs::path &source) {
    if (is_gltf(source)) return open_source_model(source);
    if (!is_native_project(source) && !is_native_level(source)) {
        throw std::invalid_argument("Open a .tproject or .tlevel document, or preview a glTF source model.");
    }
    const auto descriptor = is_native_project(source) ? std::optional(source) : find_native_project(source);
    if (!descriptor) {
        auto document = decode_native_level(read_document(source)).document;
        if (!scene_asset_references(document).empty()) throw std::runtime_error("This level needs its owning .tproject.");
        return {std::move(document), {}};
    }
    NativeProject project(*descriptor);
    OpenedLevel opened;
    project.asset_store().with_read_lock([&] {
        project.asset_store().rebuild();
        opened.document = project.read_level(is_native_project(source) ? project.startup_level() : source).level.document;
        const auto references = scene_asset_references(opened.document);
        opened.assets = assets::AssetDatabase::from_records(project.asset_store().load_closure(references));
    });
    return opened;
}

} // namespace tajs::scene
