#include "engine/scene/native_level.h"
#include "engine/entity_graph/native_graph_json.h"
#include "engine/scene/components.h"

#include <algorithm>
#include <utility>

namespace tajs::scene {
namespace {
using namespace document_json;

constexpr unsigned         schema_version = 1U;
constexpr std::string_view level_format = "tajs-level";

void require_foliage_array(Json const& placements) {
    require_array(placements);
    if (placements.size() > maximum_level_foliage) {
        throw std::invalid_argument("The Level has too many terrain foliage instances.");
    }
}

TerrainFoliageInstance read_foliage_instance(Json const& instance) {
    std::initializer_list<std::string_view> const fields{"id", "terrain", "mesh", "x_m", "z_m", "yaw", "scale"};
    require_fields(instance, fields);
    if (instance.size() != fields.size()) {
        throw std::invalid_argument("A foliage instance is missing required fields.");
    }
    return {.id = read_unsigned(instance.at("id")),
            .terrain = read_unsigned(instance.at("terrain")),
            .mesh = read_id(instance.at("mesh")),
            .x_m = read_number(instance.at("x_m")),
            .z_m = read_number(instance.at("z_m")),
            .yaw = read_number(instance.at("yaw")),
            .scale = read_number(instance.at("scale"))};
}

void require_schema(Json const& object) {
    require_object(object);
    if (read_unsigned(object.at("schema_version")) != schema_version) {
        throw std::invalid_argument("Unsupported native Level schema version.");
    }
}

Json write_level_settings(LevelDocument const& document) {
    Json value = Json::object();
    if (document.active_camera != 0U) {
        value["active_camera"] = document.active_camera;
    }
    if (document.active_sun != 0U) {
        value["active_sun"] = document.active_sun;
    }
    if (document.active_environment != 0U) {
        value["active_environment"] = document.active_environment;
    }
    if (!document.foliage.empty()) {
        auto placements = Json::array();
        for (auto const& instance : document.foliage) {
            placements.push_back({{"id", instance.id},
                                  {"terrain", instance.terrain},
                                  {"mesh", assets::asset_id_string(instance.mesh)},
                                  {"x_m", instance.x_m},
                                  {"z_m", instance.z_m},
                                  {"yaw", instance.yaw},
                                  {"scale", instance.scale}});
        }
        value["foliage"] = std::move(placements);
    }
    return value;
}

void read_level_settings(Json const& value, LevelDocument& document) {
    require_fields(value, {"active_camera", "active_sun", "active_environment", "foliage"});
    read_field(value, "active_camera", document.active_camera);
    read_field(value, "active_sun", document.active_sun);
    read_field(value, "active_environment", document.active_environment);
    if (auto const record = value.find("foliage"); record != value.end()) {
        require_foliage_array(*record);
        for (auto const& instance : *record) {
            document.foliage.push_back(read_foliage_instance(instance));
        }
    }
}

NativeLevelMetadata read_header(Json const& level) {
    require_fields(level, {"format", "schema_version", "id", "name", "revision", "settings", "graph"});
    require_schema(level);
    if (level.at("format").get_ref<std::string const&>() != level_format) {
        throw std::invalid_argument("Expected a TajsEngine level document.");
    }
    auto const revision = read_unsigned(level.at("revision"));
    if (revision == 0U) {
        throw std::invalid_argument("A native level needs a positive revision.");
    }
    return {.id = read_id(level.at("id")),
            .name = level.at("name").get<std::string>(),
            .revision = revision,
            .dependencies = {},
            .mesh_slots = {}};
}

} // namespace

std::string encode_native_level(NativeLevel const& level) {
    if (!level.id || level.revision == 0U) {
        throw std::invalid_argument("A native level needs a nonzero ID and positive revision.");
    }
    validate_active_components(level.document);
    validate_level_foliage(level.document);
    Json const value = {{"format", level_format},
                        {"schema_version", schema_version},
                        {"id", assets::asset_id_string(level.id)},
                        {"name", level.name},
                        {"revision", level.revision},
                        {"settings", write_level_settings(level.document)},
                        {"graph", native_graph_json::encode(level.document)}};
    return value.dump(2) + '\n';
}

NativeLevel decode_native_level(std::string_view const source) {
    auto const    level = parse_json(source);
    auto          header = read_header(level);
    LevelDocument document{native_graph_json::decode(level.at("graph"))};
    read_level_settings(level.at("settings"), document);
    validate_active_components(document);
    validate_level_foliage(document);
    return {.id = header.id, .name = std::move(header.name), .revision = header.revision, .document = std::move(document)};
}

NativeLevelMetadata inspect_native_level(std::string_view const source) {
    auto const  level = parse_json(source);
    auto        metadata = read_header(level);
    auto const& settings = level.at("settings");
    require_fields(settings, {"active_camera", "active_sun", "active_environment", "foliage"});
    auto references = native_graph_json::inspect(level.at("graph"));
    metadata.dependencies = std::move(references.dependencies);
    if (auto const placements = settings.find("foliage"); placements != settings.end()) {
        require_foliage_array(*placements);
        for (auto const& instance : *placements) {
            metadata.dependencies.push_back(read_foliage_instance(instance).mesh);
        }
        std::ranges::sort(metadata.dependencies);
        auto const duplicate = std::ranges::unique(metadata.dependencies);
        metadata.dependencies.erase(duplicate.begin(), duplicate.end());
    }
    metadata.mesh_slots = std::move(references.mesh_slots);
    return metadata;
}

} // namespace tajs::scene
