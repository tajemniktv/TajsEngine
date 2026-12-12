#include "engine/entity_graph/native_graph_json.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>
#include <utility>

namespace tajs::scene {
void validate_active_components(SceneDocument const& document) {
    // Linked occurrence IDs need a catalog to resolve. A projected graph can
    // validate them immediately, as can local components in any authored Scene.
    bool const defer_linked = !document.scene_projection && document.registry().count<LinkedSceneInstance>() != 0;
    auto const deferred = [&](EntityId id) { return defer_linked && id >= first_inherited_entity_id; };
    if (document.active_camera && !deferred(document.active_camera) && !document.has<CameraComponent>(document.active_camera)) {
        throw std::invalid_argument("The active camera entity needs a camera component.");
    }
    if (document.active_environment && !deferred(document.active_environment) && !document.has<Environment>(document.active_environment)) {
        throw std::invalid_argument("The active environment entity needs an environment component.");
    }
    if (document.active_sun && !deferred(document.active_sun)) {
        auto const* light = document.try_get<LightComponent>(document.active_sun);
        if (!light || light->kind != LightKind::Directional) {
            throw std::invalid_argument("The active sun entity needs a directional light component.");
        }
    }
}

void validate_scene_foliage(SceneDocument const& document) {
    if (document.foliage.size() > maximum_scene_foliage) {
        throw std::invalid_argument("The Scene has too many terrain foliage instances.");
    }
    std::unordered_set<EntityId> identities;
    for (auto const& instance : document.foliage) {
        if (!instance.id || instance.id >= document.next_entity_id || document.contains(instance.id) ||
            !identities.insert(instance.id).second || !document.contains(instance.terrain) ||
            !geometry_component(document, instance.terrain) || !instance.mesh || !std::isfinite(instance.x_m) ||
            !std::isfinite(instance.z_m) || !std::isfinite(instance.yaw) || !(instance.scale >= .1F && instance.scale <= 10.F)) {
            throw std::invalid_argument("A foliage instance needs a reserved identity, placed terrain, mesh, and finite pose.");
        }
    }
}

std::vector<assets::AssetId> graph_asset_references(SceneDocument const& document) {
    auto ids = graph_asset_references(static_cast<EntityWorld const&>(document));
    for (auto const& instance : document.foliage) {
        ids.push_back(instance.mesh);
    }
    std::ranges::sort(ids);
    auto const duplicates = std::ranges::unique(ids);
    ids.erase(duplicates.begin(), duplicates.end());
    return ids;
}
} // namespace tajs::scene

namespace tajs::scene::native_graph_json {
namespace {
using namespace document_json;

void require_foliage_array(Json const& placements) {
    require_array(placements);
    if (placements.size() > maximum_scene_foliage) {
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

Json point(DirectX::XMFLOAT3 const& value) { return Json::array({value.x, value.y, value.z}); }

DirectX::XMFLOAT3 read_point(Json const& value) {
    require_array(value);
    if (value.size() != 3U) {
        throw std::invalid_argument("Navigation bounds require three coordinates.");
    }
    return {read_number(value[0U]), read_number(value[1U]), read_number(value[2U])};
}

Json encode_bounds(Bounds const& value) { return {{"min", point(value.min)}, {"max", point(value.max)}}; }

Bounds read_bounds(Json const& value) {
    require_fields(value, {"min", "max"});
    auto const result = Bounds{read_point(value.at("min")), read_point(value.at("max"))};
    if (result.min.x >= result.max.x || result.min.y >= result.max.y || result.min.z >= result.max.z) {
        throw std::invalid_argument("Navigation bounds must be increasing.");
    }
    return result;
}

NavigationSettings read_navigation(Json const& value) {
    require_fields(value, {"bounds", "cell_m", "agent_height_m", "agent_radius_m", "step_m", "slope_degrees", "exclusions", "bake"});
    NavigationSettings result;
    result.bounds = read_bounds(value.at("bounds"));
    result.cell_m = read_number(value.at("cell_m"));
    result.agent_height_m = read_number(value.at("agent_height_m"));
    result.agent_radius_m = read_number(value.at("agent_radius_m"));
    result.step_m = read_number(value.at("step_m"));
    result.slope_degrees = read_number(value.at("slope_degrees"));
    auto const& exclusions = value.at("exclusions");
    require_array(exclusions);
    if (exclusions.size() > 4096U || result.cell_m < .05F || result.cell_m > 4.F || result.agent_height_m <= 0.F ||
        result.agent_height_m > 10.F || result.agent_radius_m < 0.F || result.agent_radius_m > 4.F || result.step_m < 0.F ||
        result.step_m > result.agent_height_m || result.slope_degrees < 0.F || result.slope_degrees >= 85.F) {
        throw std::invalid_argument("Invalid navigation settings.");
    }
    for (auto const& area : exclusions) {
        result.exclusions.push_back(read_bounds(area));
    }
    if (auto const bake = value.find("bake"); bake != value.end()) {
        require_fields(*bake, {"source_key", "column_starts", "heights"});
        NavigationBake cache;
        cache.source_key = read_unsigned(bake->at("source_key"));
        auto const& starts = bake->at("column_starts");
        auto const& heights = bake->at("heights");
        require_array(starts);
        require_array(heights);
        if (starts.size() > 65537U || heights.size() > 8'000'000U) {
            throw std::invalid_argument("Navigation bake exceeds its supported size.");
        }
        for (auto const& entry : starts)
            cache.column_starts.push_back(read_unsigned<std::uint32_t>(entry));
        for (auto const& entry : heights)
            cache.heights.push_back(read_number(entry));
        result.bake = std::move(cache);
    }
    return result;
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
    if (document.navigation) {
        auto const& nav = *document.navigation;
        Json        exclusions = Json::array();
        for (auto const& area : nav.exclusions) {
            exclusions.push_back(encode_bounds(area));
        }
        value["navigation"] = {{"bounds", encode_bounds(nav.bounds)},  {"cell_m", nav.cell_m}, {"agent_height_m", nav.agent_height_m},
                               {"agent_radius_m", nav.agent_radius_m}, {"step_m", nav.step_m}, {"slope_degrees", nav.slope_degrees},
                               {"exclusions", std::move(exclusions)}};
        if (nav.bake) {
            value["navigation"]["bake"] = {
                {"source_key", nav.bake->source_key}, {"column_starts", nav.bake->column_starts}, {"heights", nav.bake->heights}};
        }
    }
    return value;
}

void decode_scene_settings(Json const& value, SceneDocument& document) {
    require_fields(value, {"active_camera", "active_sun", "active_environment", "foliage", "navigation"});
    read_field(value, "active_camera", document.active_camera);
    read_field(value, "active_sun", document.active_sun);
    read_field(value, "active_environment", document.active_environment);
    if (auto const record = value.find("foliage"); record != value.end()) {
        require_foliage_array(*record);
        for (auto const& instance : *record) {
            document.foliage.push_back(read_foliage_instance(instance));
        }
    }
    if (auto const record = value.find("navigation"); record != value.end()) {
        document.navigation = read_navigation(*record);
    }
}

void inspect_scene_settings(Json const& value, std::vector<assets::AssetId>& dependencies) {
    require_fields(value, {"active_camera", "active_sun", "active_environment", "foliage", "navigation"});
    if (auto const record = value.find("navigation"); record != value.end()) {
        static_cast<void>(read_navigation(*record));
    }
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
