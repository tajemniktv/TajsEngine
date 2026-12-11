#include "engine/entity_graph/native_graph_json.h"

#include <algorithm>
#include <utility>

namespace tajs::scene::native_graph_json {
namespace {
using namespace document_json;

void require_foliage_array(Json const& placements) {
    require_array(placements);
    if (placements.size() > maximum_level_foliage) {
        throw std::invalid_argument("The Scene has too many terrain foliage instances.");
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

} // namespace

Json encode_scene_settings(SceneDocument const& document) {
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

void decode_scene_settings(Json const& value, SceneDocument& document) {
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

void inspect_scene_settings(Json const& value, std::vector<assets::AssetId>& dependencies) {
    require_fields(value, {"active_camera", "active_sun", "active_environment", "foliage"});
    if (auto const placements = value.find("foliage"); placements != value.end()) {
        require_foliage_array(*placements);
        for (auto const& instance : *placements) {
            dependencies.push_back(read_foliage_instance(instance).mesh);
        }
        std::ranges::sort(dependencies);
        auto const duplicate = std::ranges::unique(dependencies);
        dependencies.erase(duplicate.begin(), duplicate.end());
    }
}
} // namespace tajs::scene::native_graph_json
