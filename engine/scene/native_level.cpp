#include "engine/scene/native_level.h"
#include "engine/entity_graph/native_graph_json.h"
#include "engine/scene/components.h"

#include <utility>

namespace tajs::scene {
namespace {
using namespace document_json;

constexpr unsigned         schema_version = 1U;
constexpr std::string_view level_format = "tajs-level";

void require_schema(Json const& object) {
    require_object(object);
    if (read_unsigned(object.at("schema_version")) != schema_version) {
        throw std::invalid_argument("Unsupported native Level schema version.");
    }
}

Json write_render_settings(RenderSettingsLayer const& settings) {
    auto const& schema = render_setting_schema();
    Json        value = Json::object();
    for (std::size_t index = 0U; index < schema.size(); ++index) {
        if (!settings.fields.test(index)) {
            continue;
        }
        std::visit([&](auto member) { value[schema[index].key] = settings.values.*member; }, schema[index].member);
    }
    return value;
}

RenderSettingsLayer read_render_settings(Json const& value) {
    require_object(value);
    auto const&         schema = render_setting_schema();
    RenderSettingsLayer settings;
    for (auto entry = value.begin(); entry != value.end(); ++entry) {
        auto const& key = entry.key();
        auto const  field = std::ranges::find(schema, key, &RenderSettingDefinition::key);
        if (field == schema.end()) {
            throw std::invalid_argument("Unknown render setting '" + key + "'.");
        }
        auto const index = static_cast<std::size_t>(field - schema.begin());
        std::visit([&](auto member) { read_field(value, key, settings.values.*member); }, field->member);
        static_cast<void>(settings.fields.set(index));
    }
    return settings;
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
    return value;
}

void read_level_settings(Json const& value, LevelDocument& document) {
    require_fields(value, {"active_camera", "active_sun", "active_environment"});
    read_field(value, "active_camera", document.active_camera);
    read_field(value, "active_sun", document.active_sun);
    read_field(value, "active_environment", document.active_environment);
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

std::string encode_render_settings(RenderSettingsLayer const& layer) {
    validate_render_settings(apply_render_settings_layer({}, layer));
    return write_render_settings(layer).dump();
}

RenderSettingsLayer decode_render_settings(std::string_view const source) {
    auto const layer = read_render_settings(parse_json(source));
    validate_render_settings(layer.values);
    return layer;
}

std::string encode_native_level(NativeLevel const& level) {
    if (!level.id || level.revision == 0U) {
        throw std::invalid_argument("A native level needs a nonzero ID and positive revision.");
    }
    validate_active_components(level.document);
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
    return {.id = header.id, .name = std::move(header.name), .revision = header.revision, .document = std::move(document)};
}

NativeLevelMetadata inspect_native_level(std::string_view const source) {
    auto const level = parse_json(source);
    auto       metadata = read_header(level);
    require_fields(level.at("settings"), {"active_camera", "active_sun", "active_environment"});
    auto references = native_graph_json::inspect(level.at("graph"));
    metadata.dependencies = std::move(references.dependencies);
    metadata.mesh_slots = std::move(references.mesh_slots);
    return metadata;
}

} // namespace tajs::scene
