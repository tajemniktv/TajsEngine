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

std::string encode_native_level(NativeLevel const& level, std::filesystem::path const& project_root) {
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
                        {"settings", native_graph_json::encode_scene_settings(level.document)},
                        {"graph", native_graph_json::encode(level.document, project_root)}};
    return value.dump(2) + '\n';
}

NativeLevel decode_native_level(std::string_view const source, std::filesystem::path const& project_root) {
    auto const    level = parse_json(source);
    auto          header = read_header(level);
    LevelDocument document{native_graph_json::decode(level.at("graph"), project_root)};
    native_graph_json::decode_scene_settings(level.at("settings"), document);
    validate_active_components(document);
    validate_level_foliage(document);
    return {.id = header.id, .name = std::move(header.name), .revision = header.revision, .document = std::move(document)};
}

NativeLevelMetadata inspect_native_level(std::string_view const source) {
    auto const  level = parse_json(source);
    auto        metadata = read_header(level);
    auto const& settings = level.at("settings");
    auto        references = native_graph_json::inspect(level.at("graph"));
    metadata.dependencies = std::move(references.dependencies);
    native_graph_json::inspect_scene_settings(settings, metadata.dependencies);
    metadata.mesh_slots = std::move(references.mesh_slots);
    return metadata;
}

} // namespace tajs::scene
