#include "engine/entity_graph/native_graph.h"
#include "engine/entity_graph/native_graph_json.h"

#include <utility>
#include <limits>

namespace tajs::scene::native_graph_json {
using namespace document_json;

// Versions one and two omitted these fields. Their on-disk meaning stays
// fixed when the defaults for newly created skies change.
static constexpr ProceduralSkyParameters pre_v3_sky{
    .cloud_coverage = 0.0F, .cloud_height_m = 2'200.0F, .cloud_drift_mps = 8.0F, .star_strength = 1.0F, .night_exposure_ev = 0.0F};

Json write_sky(ProceduralSkyParameters const& sky) {
    validate_procedural_sky(sky);
    Json recipe{{"version", 2U},
                {"rayleigh_density", sky.rayleigh_density},
                {"mie_density", sky.mie_density},
                {"mie_anisotropy", sky.mie_anisotropy},
                {"observer_altitude_m", sky.observer_altitude_m},
                {"ground_albedo", sky.ground_albedo},
                {"ozone_density", sky.ozone_density},
                {"multiple_scattering", sky.multiple_scattering},
                {"width", sky.width},
                {"height", sky.height}};
    if (sky.cloud_coverage != pre_v3_sky.cloud_coverage || sky.cloud_height_m != pre_v3_sky.cloud_height_m ||
        sky.cloud_drift_mps != pre_v3_sky.cloud_drift_mps || sky.star_strength != pre_v3_sky.star_strength ||
        sky.night_exposure_ev != pre_v3_sky.night_exposure_ev) {
        recipe["version"] = 3U;
        recipe["cloud_coverage"] = sky.cloud_coverage;
        recipe["cloud_height_m"] = sky.cloud_height_m;
        recipe["cloud_drift_mps"] = sky.cloud_drift_mps;
        recipe["star_strength"] = sky.star_strength;
        recipe["night_exposure_ev"] = sky.night_exposure_ev;
    }
    return recipe;
}

ProceduralSkyParameters read_sky(Json const& recipe) {
    auto const version = read_unsigned<unsigned>(recipe.at("version"));
    if (version == 0U || version > 3U) {
        throw std::runtime_error("Unsupported native sky recipe version.");
    }
    ProceduralSkyParameters result{.rayleigh_density = read_number(recipe.at("rayleigh_density")),
                                   .mie_density = read_number(recipe.at("mie_density")),
                                   .mie_anisotropy = read_number(recipe.at("mie_anisotropy")),
                                   .observer_altitude_m = read_number(recipe.at("observer_altitude_m")),
                                   .ground_albedo = recipe.at("ground_albedo").get<std::array<float, 3U>>(),
                                   .width = read_unsigned<unsigned>(recipe.at("width")),
                                   .height = read_unsigned<unsigned>(recipe.at("height")),
                                   .ozone_density = version >= 2U ? read_number(recipe.at("ozone_density")) : 0.F,
                                   .multiple_scattering = version >= 2U ? recipe.at("multiple_scattering").get<bool>() : false,
                                   .cloud_coverage = pre_v3_sky.cloud_coverage,
                                   .cloud_height_m = pre_v3_sky.cloud_height_m,
                                   .cloud_drift_mps = pre_v3_sky.cloud_drift_mps,
                                   .star_strength = pre_v3_sky.star_strength,
                                   .night_exposure_ev = pre_v3_sky.night_exposure_ev};
    if (version >= 3U) {
        result.cloud_coverage = read_number(recipe.at("cloud_coverage"));
        result.cloud_height_m = read_number(recipe.at("cloud_height_m"));
        result.cloud_drift_mps = read_number(recipe.at("cloud_drift_mps"));
        result.star_strength = read_number(recipe.at("star_strength"));
        result.night_exposure_ev = read_number(recipe.at("night_exposure_ev"));
    }
    validate_procedural_sky(result);
    return result;
}

} // namespace tajs::scene::native_graph_json

namespace tajs::scene {
namespace {
using namespace document_json;
using DirectX::XMFLOAT3;
using DirectX::XMFLOAT4X4;

constexpr unsigned graph_schema_version = 4U;

Json write_point(XMFLOAT3 value) { return Json::array({value.x, value.y, value.z}); }

XMFLOAT3 read_point(Json const& value) {
    if (!value.is_array() || value.size() != 3U) {
        throw std::invalid_argument("Expected three coordinates.");
    }
    return {read_number(value[0U]), read_number(value[1U]), read_number(value[2U])};
}

void read_point_field(Json const& object, std::string_view key, XMFLOAT3& target) {
    if (auto const field = object.find(key); field != object.end()) {
        target = read_point(*field);
    }
}

void write_basis(Json& object, std::string_view key, XMFLOAT4X4 const& basis) {
    Json const rows = Json::array({write_point({basis._11, basis._12, basis._13}), write_point({basis._21, basis._22, basis._23}),
                                   write_point({basis._31, basis._32, basis._33})});
    if (rows != Json::array({Json::array({1, 0, 0}), Json::array({0, 1, 0}), Json::array({0, 0, 1})})) {
        object[key] = rows;
    }
}

void read_basis(Json const& object, std::string_view key, XMFLOAT4X4& basis) {
    auto const value = object.find(key);
    if (value == object.end()) {
        return;
    }
    if (!value->is_array() || value->size() != 3U) {
        throw std::invalid_argument("Expected a three-row affine basis.");
    }
    for (unsigned row = 0U; row < 3U; ++row) {
        auto const point = read_point((*value)[row]);
        basis(row, 0U) = point.x;
        basis(row, 1U) = point.y;
        basis(row, 2U) = point.z;
    }
}

Json write_camera(CameraComponent const& camera) {
    Json result = {
        {"near_m", camera.near_distance_m}, {"far_m", camera.far_distance_m}, {"vertical_fov_degrees", camera.vertical_fov_degrees}};
    if (camera.inherit_clipping) {
        result["inherit_clipping"] = true;
    }
    if (camera.aperture_f_number != CameraComponent{}.aperture_f_number) {
        result["aperture_f_number"] = camera.aperture_f_number;
    }
    if (camera.projection_kind == CameraProjection::Orthographic) {
        result["projection"] = "orthographic";
        result["orthographic_width_m"] = camera.orthographic_width_m;
        result["orthographic_height_m"] = camera.orthographic_height_m;
    }
    if (camera.aspect_ratio != 0.0F) {
        result["aspect_ratio"] = camera.aspect_ratio;
    }
    auto const nonzero = [](XMFLOAT3 value) { return value.x != 0.F || value.y != 0.F || value.z != 0.F; };
    if (nonzero(camera.medium_absorption) || nonzero(camera.medium_scattering) || camera.medium_anisotropy != 0.F) {
        result["medium_absorption"] = write_point(camera.medium_absorption);
        result["medium_scattering"] = write_point(camera.medium_scattering);
        result["medium_anisotropy"] = camera.medium_anisotropy;
    }
    return result;
}

CameraComponent read_camera(Json const& value) {
    require_fields(value, {"near_m", "far_m", "vertical_fov_degrees", "projection", "aspect_ratio", "orthographic_width_m",
                           "orthographic_height_m", "medium_absorption", "medium_scattering", "medium_anisotropy", "inherit_clipping",
                           "aperture_f_number"});
    CameraComponent camera;
    read_field(value, "near_m", camera.near_distance_m);
    read_field(value, "far_m", camera.far_distance_m);
    read_field(value, "inherit_clipping", camera.inherit_clipping);
    read_field(value, "aperture_f_number", camera.aperture_f_number);
    read_field(value, "vertical_fov_degrees", camera.vertical_fov_degrees);
    read_field(value, "aspect_ratio", camera.aspect_ratio);
    read_field(value, "orthographic_width_m", camera.orthographic_width_m);
    read_field(value, "orthographic_height_m", camera.orthographic_height_m);
    read_point_field(value, "medium_absorption", camera.medium_absorption);
    read_point_field(value, "medium_scattering", camera.medium_scattering);
    read_field(value, "medium_anisotropy", camera.medium_anisotropy);
    if (auto const projection = value.find("projection"); projection != value.end()) {
        auto const name = projection->get<std::string>();
        if (name == "orthographic") {
            camera.projection_kind = CameraProjection::Orthographic;
        } else if (name != "perspective") {
            throw std::invalid_argument("Unknown camera projection.");
        }
    }
    return camera;
}

Json write_light(LightComponent const& light) {
    auto const& properties = light.properties;
    auto const  kind = light.kind == LightKind::Directional ? "directional" : light.kind == LightKind::Spot ? "spot" : "point";
    return {{"kind", kind},
            {"color", write_point(properties.color)},
            {"intensity", properties.intensity},
            {"range_m", properties.range},
            {"inner_degrees", properties.inner_degrees},
            {"outer_degrees", properties.outer_degrees},
            {"shadows", properties.shadows}};
}

LightComponent read_light(Json const& value) {
    require_fields(value, {"kind", "color", "intensity", "range_m", "inner_degrees", "outer_degrees", "shadows"});
    auto const     kind = value.at("kind").get<std::string>();
    LightComponent light;
    if (kind == "directional") {
        light.kind = LightKind::Directional;
    } else if (kind == "spot") {
        light.kind = LightKind::Spot;
    } else if (kind != "point") {
        throw std::invalid_argument("Unknown light kind.");
    }
    auto& properties = light.properties;
    read_point_field(value, "color", properties.color);
    read_field(value, "intensity", properties.intensity);
    read_field(value, "range_m", properties.range);
    read_field(value, "inner_degrees", properties.inner_degrees);
    read_field(value, "outer_degrees", properties.outer_degrees);
    read_field(value, "shadows", properties.shadows);
    return light;
}

Json write_environment(Environment const& environment) {
    Json value = {{"strength", environment.strength}, {"yaw_degrees", environment.yaw_degrees}};
    if (environment.pitch_degrees != 0.0F) {
        value["pitch_degrees"] = environment.pitch_degrees;
    }
    if (environment.roll_degrees != 0.0F) {
        value["roll_degrees"] = environment.roll_degrees;
    }
    if (environment.sky_clock) {
        auto const& clock = *environment.sky_clock;
        value["sky_clock"] = {{"date", clock.date},
                              {"hours", clock.hours},
                              {"latitude_degrees", clock.latitude_degrees},
                              {"longitude_degrees", clock.longitude_degrees},
                              {"utc_offset_hours", clock.utc_offset_hours},
                              {"sun_lux", clock.sun_lux},
                              {"moon_lux", clock.moon_lux},
                              {"minutes_per_second", clock.minutes_per_second},
                              {"playing", clock.playing}};
    }
    if (environment.aerial_strength != 0.0F) {
        value["aerial_strength"] = environment.aerial_strength;
    }
    constexpr Environment defaults;
    if (environment.fog_density_per_m != defaults.fog_density_per_m || environment.fog_base_height_m != defaults.fog_base_height_m ||
        environment.fog_height_falloff_m != defaults.fog_height_falloff_m || environment.fog_range_m != defaults.fog_range_m) {
        value["fog"] = {{"density_per_m", environment.fog_density_per_m},
                        {"base_height_m", environment.fog_base_height_m},
                        {"height_falloff_m", environment.fog_height_falloff_m},
                        {"range_m", environment.fog_range_m}};
    }
    if (environment.texture) {
        value["texture"] = assets::asset_id_string(environment.texture);
    }
    // Keep None explicit so a linked override can suppress a later source texture.
    if (!environment.texture || environment.source != EnvironmentSource::None) {
        value["source"] = environment_source_key(environment.sky_source());
    }
    if (environment.source == EnvironmentSource::ProceduralAtmosphere || environment.procedural_sky != defaults.procedural_sky) {
        value["procedural_sky"] = native_graph_json::write_sky(environment.procedural_sky);
    }
    if (environment.source == EnvironmentSource::SolidColor || environment.solid_color != defaults.solid_color) {
        value["solid_color"] = environment.solid_color;
    }
    return value;
}

Environment read_environment(Json const& value) {
    require_fields(value, {"strength", "yaw_degrees", "texture", "pitch_degrees", "roll_degrees", "sky_clock", "aerial_strength", "fog",
                           "source", "procedural_sky", "solid_color"});
    Environment environment;
    read_field(value, "strength", environment.strength);
    read_field(value, "yaw_degrees", environment.yaw_degrees);
    read_field(value, "pitch_degrees", environment.pitch_degrees);
    read_field(value, "roll_degrees", environment.roll_degrees);
    if (auto const source = value.find("sky_clock"); source != value.end()) {
        require_fields(*source, {"date", "hours", "latitude_degrees", "longitude_degrees", "utc_offset_hours", "sun_lux", "moon_lux",
                                 "minutes_per_second", "playing"});
        auto& clock = environment.sky_clock.emplace();
        read_field(*source, "date", clock.date);
        read_field(*source, "hours", clock.hours);
        read_field(*source, "latitude_degrees", clock.latitude_degrees);
        read_field(*source, "longitude_degrees", clock.longitude_degrees);
        read_field(*source, "utc_offset_hours", clock.utc_offset_hours);
        read_field(*source, "sun_lux", clock.sun_lux);
        read_field(*source, "moon_lux", clock.moon_lux);
        read_field(*source, "minutes_per_second", clock.minutes_per_second);
        read_field(*source, "playing", clock.playing);
    }
    read_field(value, "aerial_strength", environment.aerial_strength);
    if (auto const fog = value.find("fog"); fog != value.end()) {
        require_fields(*fog, {"density_per_m", "base_height_m", "height_falloff_m", "range_m"});
        read_field(*fog, "density_per_m", environment.fog_density_per_m);
        read_field(*fog, "base_height_m", environment.fog_base_height_m);
        read_field(*fog, "height_falloff_m", environment.fog_height_falloff_m);
        read_field(*fog, "range_m", environment.fog_range_m);
    }
    if (auto const texture = value.find("texture"); texture != value.end()) {
        environment.texture = read_id(*texture);
    }
    if (auto const source = value.find("source"); source != value.end()) {
        environment.source = parse_environment_source(source->get_ref<std::string const&>());
        if (environment.source != EnvironmentSource::Texture) {
            // A sparse instance override may have inherited the source Scene's texture.
            environment.texture = {};
        }
    }
    if (auto const recipe = value.find("procedural_sky"); recipe != value.end()) {
        environment.procedural_sky = native_graph_json::read_sky(*recipe);
    }
    if (auto const color = value.find("solid_color"); color != value.end()) {
        auto const rgb = read_point(*color);
        environment.solid_color = {rgb.x, rgb.y, rgb.z};
    }
    return environment;
}

Json write_collider(ColliderComponent const& collider) {
    using Kind = ColliderComponent::Kind;
    auto const kind = collider.kind == Kind::Mesh ? "mesh" : collider.kind == Kind::Sphere ? "sphere" : "box";
    Json       value = {{"kind", kind}, {"dimensions_m", write_point(collider.dimensions_m)}};
    if (collider.mesh) {
        value["mesh"] = assets::asset_id_string(collider.mesh);
    }
    return value;
}

ColliderComponent read_collider(Json const& value) {
    require_object(value);
    using Kind = ColliderComponent::Kind;
    auto const        kind = value.at("kind").get<std::string>();
    ColliderComponent collider;
    if (kind == "mesh") {
        collider.kind = Kind::Mesh;
    } else if (kind == "sphere") {
        collider.kind = Kind::Sphere;
    } else if (kind != "box") {
        throw std::invalid_argument("Unknown collider kind.");
    }
    read_point_field(value, "dimensions_m", collider.dimensions_m);
    if (auto const mesh = value.find("mesh"); mesh != value.end()) {
        collider.mesh = read_id(*mesh);
    }
    return collider;
}

Json write_mesh(StaticMeshComponent const& component) {
    Json value = Json::object();
    if (component.mesh) {
        value["mesh"] = assets::asset_id_string(component.mesh);
    }
    if (!component.visible) {
        value["visible"] = false;
    }
    if (!component.casts_shadows) {
        value["casts_shadows"] = false;
    }
    if (!component.collision_enabled) {
        value["collision_enabled"] = false;
    }
    if (component.anchor_height_m) {
        value["anchor_height_m"] = *component.anchor_height_m;
    }
    if (component.terrain_region) {
        value["region"] = Json::array({component.terrain_region->x, component.terrain_region->z});
    }
    if (!component.materials.empty()) {
        auto& materials = value["materials"] = Json::object();
        for (auto const& slot : component.materials) {
            materials[slot.slot] = assets::asset_id_string(slot.material);
        }
    }
    return value;
}

StaticMeshComponent read_mesh(Json const& value, bool local = false) {
    require_fields(value, {"mesh", "materials", "visible", "casts_shadows", "collision_enabled", "anchor_height_m", "region"});
    StaticMeshComponent component;
    if (!local || value.contains("mesh")) {
        component.mesh = read_id(value.at("mesh"));
    }
    read_field(value, "visible", component.visible);
    read_field(value, "casts_shadows", component.casts_shadows);
    read_field(value, "collision_enabled", component.collision_enabled);
    if (auto const height = value.find("anchor_height_m"); height != value.end()) {
        component.anchor_height_m = read_number(*height);
    }
    if (auto const region = value.find("region"); region != value.end()) {
        if (!region->is_array() || region->size() != 2U || component.anchor_height_m) {
            throw std::invalid_argument("Invalid terrain region.");
        }
        auto const coordinate = [](Json const& field) {
            auto const number = read_number(field);
            if (!field.is_number_integer() || number < -32768.F || number > 32767.F) {
                throw std::invalid_argument("Invalid terrain region coordinate.");
            }
            return static_cast<int>(number);
        };
        component.terrain_region = TerrainRegion{coordinate(region->at(0)), coordinate(region->at(1))};
    }
    if (auto const materials = value.find("materials"); materials != value.end()) {
        require_object(*materials);
        for (auto const& [slot, id] : materials->items()) {
            component.materials.push_back({.slot = slot, .material = read_id(id)});
        }
    }
    return component;
}

Json write_terrain(TerrainComponent const& component, std::filesystem::path const& project_root) {
    auto value = write_mesh(component.surface);
    if (component.local) {
        value["data"] = assets::encode_local_terrain(*component.local, project_root);
    }
    return value;
}

TerrainComponent read_terrain(Json value, std::filesystem::path const& project_root) {
    TerrainComponent component;
    if (auto const local = value.find("data"); local != value.end()) {
        component.local = assets::decode_local_terrain(*local, project_root);
        value.erase(local);
    }
    component.surface = read_mesh(value, bool(component.local));
    return component;
}

Json write_scene_instance(LinkedSceneInstance const& instance) {
    Json       value = {{"source", assets::asset_id_string(instance.source)}};
    auto const write_overrides = [&](std::string_view field, std::vector<SceneEntityOverride> const& overrides) {
        if (overrides.empty()) {
            return;
        }
        auto& entries = value[field] = Json::array();
        for (auto const& override : overrides) {
            Json path = Json::array();
            for (auto const& key : override.path) {
                path.push_back({{"scene", assets::asset_id_string(key.composition)}, {"entity", key.entity}});
            }
            Json properties = Json::array();
            for (auto const& property : override.properties) {
                Json entry = {{"property", property.property}};
                if (property.value) {
                    entry["value"] = parse_json(*property.value);
                } else {
                    entry["remove"] = true;
                }
                properties.push_back(std::move(entry));
            }
            entries.push_back({{"path", std::move(path)}, {"properties", std::move(properties)}});
        }
    };
    write_overrides("overrides", instance.overrides);
    write_overrides("placement_baseline", instance.placement_baseline);
    return value;
}

LinkedSceneInstance read_scene_instance(Json const& value, bool legacy = false) {
    if (legacy) {
        require_fields(value, {"source", "overrides", "preserve_source_pose"});
    } else {
        require_fields(value, {"source", "overrides", "placement_baseline"});
    }
    LinkedSceneInstance instance{.source = read_id(value.at("source"))};
    if (legacy) {
        bool preserve_source_pose = false;
        read_field(value, "preserve_source_pose", preserve_source_pose);
        instance.merge_legacy_root = !preserve_source_pose;
    }
    auto const read_overrides = [&](std::string_view field, std::vector<SceneEntityOverride>& overrides) {
        auto const entries = value.find(field);
        if (entries == value.end()) {
            return;
        }
        require_array(*entries);
        for (auto const& entry : *entries) {
            require_fields(entry, {"path", "properties"});
            SceneEntityOverride override;
            require_array(entry.at("path"));
            for (auto const& key : entry.at("path")) {
                auto const scene_key = legacy ? "composition" : "scene";
                require_fields(key, {scene_key, "entity"});
                auto const id = read_unsigned(key.at("entity"));
                if (id == 0U) {
                    throw std::invalid_argument("Composition override paths need nonzero source entity IDs.");
                }
                override.path.push_back({read_id(key.at(scene_key)), id});
            }
            if (override.path.empty() || override.path.front().composition != instance.source ||
                std::ranges::any_of(overrides, [&](auto const& previous) { return previous.path == override.path; })) {
                throw std::invalid_argument("Composition override paths must be unique and belong to the source.");
            }
            require_array(entry.at("properties"));
            for (auto const& field : entry.at("properties")) {
                require_fields(field, {"property", "value", "remove"});
                ScenePropertyOverride property{.property = field.at("property").get<std::string>()};
                auto const&           key = property.property;
                if (!(key == "/name" || key == "/position" || key.starts_with("/position/") || key == "/basis" ||
                      key == "/rotation_degrees" || key == "/scale" || key.starts_with("/components/")) ||
                    std::ranges::contains(override.properties, key, &ScenePropertyOverride::property)) {
                    throw std::invalid_argument("Composition overrides require unique editable property paths.");
                }
                static_cast<void>(Json::json_pointer(key));
                bool const has_value = field.contains("value");
                bool const remove = field.value("remove", false);
                if (has_value == remove) {
                    throw std::invalid_argument("A Composition override must contain a value or remove its property.");
                }
                if (has_value) {
                    property.value = field.at("value").dump();
                }
                override.properties.push_back(std::move(property));
            }
            overrides.push_back(std::move(override));
        }
    };
    read_overrides("overrides", instance.overrides);
    read_overrides("placement_baseline", instance.placement_baseline);
    return instance;
}

Json write_entity(EntityRecord const& entity, std::filesystem::path const& project_root = {}) {
    Json value = {{"id", entity.id}, {"name", entity.name}, {"position", write_point(entity.position)}};
    if (entity.parent != 0U) {
        value["parent"] = entity.parent;
    }
    write_basis(value, "basis", entity.local_basis);
    if (entity.authored_rotation_degrees) {
        value["rotation_degrees"] = write_point(*entity.authored_rotation_degrees);
    }
    if (entity.authored_scale) {
        value["scale"] = write_point(*entity.authored_scale);
    }
    Json        components = Json::object();
    auto const& parts = entity.components;
    if (parts.static_mesh) {
        components["static_mesh"] = write_mesh(*parts.static_mesh);
    }
    if (parts.terrain) {
        components["terrain"] = write_terrain(*parts.terrain, project_root);
    }
    if (parts.light) {
        components["light"] = write_light(*parts.light);
    }
    if (parts.camera) {
        components["camera"] = write_camera(*parts.camera);
    }
    if (parts.environment) {
        components["environment"] = write_environment(*parts.environment);
    }
    if (parts.collider) {
        components["collider"] = write_collider(*parts.collider);
    }
    if (parts.script) {
        auto const source = parts.script->source.generic_u8string();
        components["script"] = {{"source", std::string(source.begin(), source.end())}};
    }
    if (parts.visibility) {
        components["visibility"] = {{"visible", parts.visibility->visible}};
    }
    if (parts.animation_player) {
        auto const& player = *parts.animation_player;
        components["animation_player"] = {{"source", assets::asset_id_string(player.source)},
                                          {"clip", player.clip},
                                          {"time_seconds", player.time_seconds},
                                          {"speed", player.speed},
                                          {"playing", player.playing},
                                          {"loop", player.loop}};
    }
    if (parts.animation_node) {
        auto const& node = *parts.animation_node;
        components["animation_node"] = {{"index", node.index}, {"apply_transform", node.apply_transform}};
        if (node.morph_weights) {
            components["animation_node"]["weights"] = *node.morph_weights;
        }
    }
    if (!components.empty()) {
        value["components"] = std::move(components);
    }
    if (entity.composition) {
        value["scene_instance"] = write_scene_instance(*entity.composition);
    }
    return value;
}

EntityRecord read_entity(Json const& value, std::filesystem::path const& project_root = {}, bool legacy = false) {
    auto const instance_key = legacy ? "composition" : "scene_instance";
    require_fields(value, {"id", "name", "parent", "position", "basis", "rotation_degrees", "scale", "components", instance_key});
    EntityRecord entity;
    entity.id = read_unsigned(value.at("id"));
    entity.name = value.value("name", "");
    read_field(value, "parent", entity.parent);
    read_point_field(value, "position", entity.position);
    read_basis(value, "basis", entity.local_basis);
    if (auto const rotation = value.find("rotation_degrees"); rotation != value.end()) {
        entity.authored_rotation_degrees = read_point(*rotation);
    }
    if (auto const scale = value.find("scale"); scale != value.end()) {
        entity.authored_scale = read_point(*scale);
    }
    if (auto const components = value.find("components"); components != value.end()) {
        require_object(*components);
        auto& parts = entity.components;
        for (auto const& [kind, data] : components->items()) {
            if (kind == "static_mesh") {
                parts.static_mesh = read_mesh(data);
            } else if (kind == "terrain") {
                parts.terrain = read_terrain(data, project_root);
            } else if (kind == "light") {
                parts.light = read_light(data);
            } else if (kind == "camera") {
                parts.camera = read_camera(data);
            } else if (kind == "environment") {
                parts.environment = read_environment(data);
            } else if (kind == "collider") {
                parts.collider = read_collider(data);
            } else if (kind == "visibility") {
                require_fields(data, {"visible"});
                parts.visibility = VisibilityComponent{};
                read_field(data, "visible", parts.visibility->visible);
            } else if (kind == "animation_player") {
                require_fields(data, {"source", "clip", "time_seconds", "speed", "playing", "loop"});
                auto& player = parts.animation_player.emplace();
                player.source = read_id(data.at("source"));
                auto const clip = read_unsigned(data.at("clip"));
                if (clip > std::numeric_limits<std::uint32_t>::max()) {
                    throw std::invalid_argument("Animation clip index is too large.");
                }
                player.clip = static_cast<std::uint32_t>(clip);
                read_field(data, "time_seconds", player.time_seconds);
                read_field(data, "speed", player.speed);
                read_field(data, "playing", player.playing);
                read_field(data, "loop", player.loop);
            } else if (kind == "animation_node") {
                require_fields(data, {"index", "apply_transform", "weights"});
                auto&      node = parts.animation_node.emplace();
                auto const index = read_unsigned(data.at("index"));
                if (index > std::numeric_limits<std::uint32_t>::max()) {
                    throw std::invalid_argument("Animation node index is too large.");
                }
                node.index = static_cast<std::uint32_t>(index);
                read_field(data, "apply_transform", node.apply_transform);
                if (auto const weights = data.find("weights"); weights != data.end()) {
                    if (!weights->is_array()) {
                        throw std::invalid_argument("Morph weights must be an array.");
                    }
                    auto& values = node.morph_weights.emplace();
                    for (auto const& value : *weights) {
                        values.push_back(read_number(value));
                    }
                }
            } else if (kind == "script") {
                auto const source = data.at("source").get<std::string>();
                if (source.find('\0') != std::string::npos) {
                    throw std::invalid_argument("Expected a valid script path.");
                }
                parts.script = ScriptComponent{std::filesystem::path(std::u8string(source.begin(), source.end()))};
            } else {
                throw std::invalid_argument(std::format("Unknown component '{}'.", kind));
            }
        }
    }
    if (auto const instance = value.find(instance_key); instance != value.end()) {
        entity.composition = read_scene_instance(*instance, legacy);
    }
    return entity;
}

Json write_graph(EntityWorld const& document, std::filesystem::path const& project_root) {
    Json entities = Json::array();
    for (auto const id : document.entities()) {
        auto const entity = document.record(id);
        if (entity.composition && entity.composition->merge_legacy_root) {
            throw std::invalid_argument("Convert legacy Composition placements before saving a Scene.");
        }
        entities.push_back(write_entity(entity, project_root));
    }
    return {{"schema_version", graph_schema_version}, {"next_entity_id", document.next_entity_id}, {"entities", std::move(entities)}};
}

Json const& graph_entities(Json const& graph) {
    require_fields(graph, {"schema_version", "next_entity_id", "entities"});
    auto const version = read_unsigned<unsigned>(graph.at("schema_version"));
    if (version != 2U && version != 3U && version != graph_schema_version) {
        throw std::invalid_argument("Unsupported native graph schema version.");
    }
    auto const& entities = graph.at("entities");
    require_array(entities);
    return entities;
}

void read_graph(Json const& graph, EntityWorld& document, std::filesystem::path const& project_root, bool legacy = false) {
    auto const& entities = graph_entities(graph);
    auto const  next = read_unsigned(graph.at("next_entity_id"));
    document.reserve(entities.size());
    for (auto const& entity : entities) {
        auto value = read_entity(entity, project_root, legacy);
        if (value.id == 0) {
            throw std::invalid_argument("A saved entity needs a nonzero persistent ID.");
        }
        document.insert(std::move(value));
    }
    // Preserve and validate the authored allocator, rather than silently repairing it.
    document.next_entity_id = next;
}

void collect_reference(Json const& object, std::string_view key, std::vector<assets::AssetId>& references) {
    require_object(object);
    if (auto const field = object.find(key); field != object.end()) {
        references.push_back(read_id(*field));
    }
}

void inspect_mesh_component(Json const& components, std::string_view key, Json const& entity, GraphReferences& result) {
    auto const component = components.find(key);
    if (component == components.end()) {
        return;
    }
    auto const& mesh = *component;
    require_object(mesh);
    assets::AssetId mesh_id;
    if (auto const data = mesh.find("data"); data != mesh.end()) {
        auto const dependencies = assets::inspect_local_terrain(*data);
        result.dependencies.insert(result.dependencies.end(), dependencies.begin(), dependencies.end());
    } else {
        mesh_id = read_id(mesh.at("mesh"));
        result.dependencies.push_back(mesh_id);
    }
    auto const materials = mesh.find("materials");
    if (materials == mesh.end()) {
        return;
    }
    require_object(*materials);
    auto const entity_id = read_unsigned(entity.at("id"));
    for (auto const& [slot, material] : materials->items()) {
        auto const material_id = read_id(material);
        result.dependencies.push_back(material_id);
        if (mesh_id) {
            result.mesh_slots.push_back({.mesh = mesh_id, .slot = slot, .entity = entity_id, .material = material_id});
        }
    }
}

GraphReferences inspect_graph(Json const& graph) {
    GraphReferences result;
    for (auto const& entity : graph_entities(graph)) {
        require_object(entity);
        if (entity.contains("composition")) {
            throw std::invalid_argument("Legacy Composition links require a project Scene upgrade.");
        }
        if (auto const instance = entity.find("scene_instance"); instance != entity.end()) {
            auto const link = read_scene_instance(*instance);
            result.dependencies.push_back(link.source);
            auto const references = scene_override_references(link);
            result.dependencies.insert(result.dependencies.end(), references.begin(), references.end());
        }
        auto const components = entity.find("components");
        if (components == entity.end()) {
            continue;
        }
        require_object(*components);
        inspect_mesh_component(*components, "static_mesh", entity, result);
        inspect_mesh_component(*components, "terrain", entity, result);
        if (auto const environment = components->find("environment"); environment != components->end()) {
            collect_reference(*environment, "texture", result.dependencies);
        }
        if (auto const collider = components->find("collider"); collider != components->end()) {
            collect_reference(*collider, "mesh", result.dependencies);
        }
        if (auto const player = components->find("animation_player"); player != components->end()) {
            collect_reference(*player, "source", result.dependencies);
        }
    }
    std::ranges::sort(result.dependencies);
    auto const duplicates = std::ranges::unique(result.dependencies);
    static_cast<void>(result.dependencies.erase(duplicates.begin(), duplicates.end()));
    return result;
}

} // namespace

namespace native_graph_json {
document_json::Json encode(EntityWorld const& graph, std::filesystem::path const& project_root) {
    if (graph.scene_projection) {
        throw std::invalid_argument("Store Composition edits before saving an expanded graph.");
    }
    static_cast<void>(validate_graph(graph));
    return write_graph(graph, project_root);
}

EntityWorld decode(document_json::Json const& value, std::filesystem::path const& project_root) {
    EntityWorld graph;
    read_graph(value, graph, project_root);
    static_cast<void>(validate_graph(graph));
    return graph;
}

EntityWorld decode_for_scene_upgrade(document_json::Json const& value, std::filesystem::path const& project_root) {
    EntityWorld graph;
    read_graph(value, graph, project_root, true);
    static_cast<void>(validate_graph(graph));
    return graph;
}

GraphReferences inspect(document_json::Json const& value) { return inspect_graph(value); }

document_json::Json encode_entity(EntityRecord const& entity) { return write_entity(entity); }

EntityRecord decode_entity(document_json::Json const& value) { return read_entity(value); }
} // namespace native_graph_json

void validate_scene_instance(LinkedSceneInstance const& instance) {
    static_cast<void>(read_scene_instance(write_scene_instance(instance)));
}

std::vector<assets::AssetId> scene_override_references(LinkedSceneInstance const& instance) {
    std::vector<assets::AssetId> references;
    auto const                   collect = [&](SceneEntityOverride const& override) {
        for (auto const& property : override.properties) {
            if (!property.value) {
                continue;
            }
            auto const  value = document_json::parse_json(*property.value);
            auto const& path = property.property;
            auto const  add = [&](Json const& id) { references.push_back(document_json::read_id(id)); };
            if (path == "/components/static_mesh/mesh" || path == "/components/terrain/mesh" || path == "/components/environment/texture" ||
                path == "/components/collider/mesh" || path == "/components/animation_player/source" ||
                path.starts_with("/components/static_mesh/materials/") || path.starts_with("/components/terrain/materials/")) {
                add(value);
            } else if (path == "/components/static_mesh/materials" || path == "/components/terrain/materials") {
                document_json::require_object(value);
                for (auto const& id : value) {
                    add(id);
                }
            } else if (path == "/components/static_mesh" || path == "/components/terrain" || path == "/components/collider") {
                collect_reference(value, "mesh", references);
                if (value.contains("materials")) {
                    document_json::require_object(value.at("materials"));
                    for (auto const& id : value.at("materials")) {
                        add(id);
                    }
                }
                if (path == "/components/terrain" && value.contains("data")) {
                    auto const dependencies = assets::inspect_local_terrain(value.at("data"));
                    references.insert(references.end(), dependencies.begin(), dependencies.end());
                }
            } else if (path == "/components/terrain/data") {
                auto const dependencies = assets::inspect_local_terrain(value);
                references.insert(references.end(), dependencies.begin(), dependencies.end());
            } else if (path == "/components/environment") {
                collect_reference(value, "texture", references);
            } else if (path == "/components/animation_player") {
                collect_reference(value, "source", references);
            }
        }
    };
    std::ranges::for_each(instance.placement_baseline, collect);
    std::ranges::for_each(instance.overrides, collect);
    std::ranges::sort(references);
    auto const duplicates = std::ranges::unique(references);
    references.erase(duplicates.begin(), duplicates.end());
    return references;
}

std::string encode_native_graph(EntityWorld const& graph) { return native_graph_json::encode(graph).dump(); }

EntityWorld decode_native_graph(std::string_view const source) { return native_graph_json::decode(parse_json(source)); }

GraphReferences inspect_native_graph_references(std::string_view const source) { return native_graph_json::inspect(parse_json(source)); }
} // namespace tajs::scene
