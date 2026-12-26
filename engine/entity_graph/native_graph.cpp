#include "engine/entity_graph/native_graph.h"
#include "engine/entity_graph/native_graph_json.h"

#include <limits>
#include <tuple>
#include <utility>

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

template <typename Visitor> void visit_component(std::string_view kind, Visitor const& visit) {
    bool found = false;
    for_each_authored_component([&](auto descriptor) {
        if (!found && descriptor.field == kind) {
            visit(descriptor);
            found = true;
        }
    });
    if (!found) {
        throw std::invalid_argument(std::format("Unknown component '{}'.", kind));
    }
}

template <typename T> void write_asset_fields(Json& value, T const& component) {
    for (auto const& [name, member] : AuthoredComponent<T>::asset_fields()) {
        if (auto const id = component.*member) {
            value[name] = assets::asset_id_string(id);
        }
    }
}

template <typename T> void read_asset_fields(Json const& value, T& component) {
    for (auto const& [name, member] : AuthoredComponent<T>::asset_fields()) {
        if (auto const field = value.find(name); field != value.end()) {
            component.*member = read_id(*field);
        }
    }
}

template <typename T> void require_component_fields(Json const& value, std::initializer_list<std::string_view> ordinary) {
    require_object(value);
    auto const assets = AuthoredComponent<T>::asset_fields();
    auto const entities = AuthoredComponent<T>::entity_fields();
    for (auto const& [key, field] : value.items()) {
        auto const matches = [&](auto const& reference) { return reference.first == key; };
        if (!std::ranges::contains(ordinary, key) && !std::ranges::any_of(assets, matches) && !std::ranges::any_of(entities, matches)) {
            throw std::invalid_argument(std::format("Unknown document field '{}'.", key));
        }
    }
}

template <typename T> void read_component_field(Json const& value, std::string_view name, T& field) {
    if constexpr (std::is_integral_v<T> && std::is_signed_v<T>) {
        auto const entry = value.find(name);
        if (entry == value.end()) {
            return;
        }
        if (!entry->is_number_integer() ||
            (entry->is_number_unsigned() && entry->get<std::uint64_t>() > static_cast<std::uint64_t>(std::numeric_limits<T>::max()))) {
            throw std::invalid_argument("Expected an integer in range.");
        }
        auto const number = entry->get<std::int64_t>();
        if (number < std::numeric_limits<T>::min() || number > std::numeric_limits<T>::max()) {
            throw std::invalid_argument("Expected an integer in range.");
        }
        field = static_cast<T>(number);
    } else {
        read_field(value, name, field);
    }
}

template <typename T> Json write_component(T const& component, project::ObjectAccess const&) {
    Json value = Json::object();
    std::apply([&](auto... field) { ((value[field.first] = component.*field.second), ...); }, AuthoredComponent<T>::scalar_fields());
    write_asset_fields(value, component);
    for (auto const& [name, member] : AuthoredComponent<T>::entity_fields()) {
        if (auto const id = component.*member) {
            value[name] = id;
        }
    }
    return value;
}

template <typename T> T read_component(std::type_identity<T>, Json const& value, project::ObjectAccess const&) {
    T component;
    std::apply(
        [&](auto... field) {
            require_component_fields<T>(value, {field.first...});
            (read_component_field(value, field.first, component.*field.second), ...);
        },
        AuthoredComponent<T>::scalar_fields());
    read_asset_fields(value, component);
    for (auto const& [name, member] : AuthoredComponent<T>::entity_fields()) {
        read_field(value, name, component.*member);
    }
    return component;
}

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

Json write_component(CameraComponent const& camera, project::ObjectAccess const&) {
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

CameraComponent read_component(std::type_identity<CameraComponent>, Json const& value, project::ObjectAccess const&) {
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

Json write_component(LightComponent const& light, project::ObjectAccess const&) {
    auto const& properties = light.properties;
    auto const  kind = light.kind == LightKind::Directional ? "directional"
                       : light.kind == LightKind::Spot      ? "spot"
                       : light.kind == LightKind::Area      ? "area"
                                                            : "point";
    Json        result{{"kind", kind},
                       {"color", write_point(properties.color)},
                       {"intensity", properties.intensity},
                       {"range_m", properties.range},
                       {"inner_degrees", properties.inner_degrees},
                       {"outer_degrees", properties.outer_degrees},
                       {"shadows", properties.shadows}};
    if (light.kind == LightKind::Area) {
        result["width_m"] = properties.width_m;
        result["height_m"] = properties.height_m;
        result["ellipse"] = properties.ellipse;
        if (properties.dense_aperture)
            result["dense_aperture"] = true;
    }
    return result;
}

LightComponent read_component(std::type_identity<LightComponent>, Json const& value, project::ObjectAccess const&) {
    if (value.at("kind") == "area") {
        require_fields(value, {"kind", "color", "intensity", "range_m", "inner_degrees", "outer_degrees", "shadows", "width_m", "height_m",
                               "ellipse", "dense_aperture"});
    } else {
        require_fields(value, {"kind", "color", "intensity", "range_m", "inner_degrees", "outer_degrees", "shadows"});
    }
    auto const     kind = value.at("kind").get<std::string>();
    LightComponent light;
    if (kind == "directional") {
        light.kind = LightKind::Directional;
    } else if (kind == "spot") {
        light.kind = LightKind::Spot;
    } else if (kind == "area") {
        light.kind = LightKind::Area;
        read_field(value, "width_m", light.properties.width_m);
        read_field(value, "height_m", light.properties.height_m);
        read_field(value, "ellipse", light.properties.ellipse);
        if (value.contains("dense_aperture"))
            read_field(value, "dense_aperture", light.properties.dense_aperture);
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

Json write_component(Environment const& environment, project::ObjectAccess const&) {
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
    write_asset_fields(value, environment);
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

Environment read_component(std::type_identity<Environment>, Json const& value, project::ObjectAccess const&) {
    require_component_fields<Environment>(value, {"strength", "yaw_degrees", "pitch_degrees", "roll_degrees", "sky_clock",
                                                  "aerial_strength", "fog", "source", "procedural_sky", "solid_color"});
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
    read_asset_fields(value, environment);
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

Json write_component(ColliderComponent const& collider, project::ObjectAccess const&) {
    using Kind = ColliderComponent::Kind;
    auto const kind = collider.kind == Kind::Mesh ? "mesh" : collider.kind == Kind::Sphere ? "sphere" : "box";
    Json       value = {{"kind", kind}, {"dimensions_m", write_point(collider.dimensions_m)}};
    write_asset_fields(value, collider);
    return value;
}

ColliderComponent read_component(std::type_identity<ColliderComponent>, Json const& value, project::ObjectAccess const&) {
    require_component_fields<ColliderComponent>(value, {"kind", "dimensions_m"});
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
    read_asset_fields(value, collider);
    return collider;
}

Json write_component(StaticMeshComponent const& component, project::ObjectAccess const&) {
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
    require_fields(value, {"mesh", "materials", "visible", "casts_shadows", "collision_enabled", "anchor_height_m", "region", "data"});
    if (!local && value.contains("data")) {
        throw std::invalid_argument("Embedded terrain data requires a Terrain component.");
    }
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

StaticMeshComponent read_component(std::type_identity<StaticMeshComponent>, Json const& value, project::ObjectAccess const&) {
    return read_mesh(value);
}

Json write_component(TerrainComponent const& component, project::ObjectAccess const& project_root) {
    auto value = write_component(component.surface, project_root);
    if (component.local) {
        value["data"] = assets::encode_local_terrain(*component.local, project_root);
    }
    return value;
}

TerrainComponent read_component(std::type_identity<TerrainComponent>, Json const& value, project::ObjectAccess const& project_root) {
    TerrainComponent component;
    if (auto const local = value.find("data"); local != value.end()) {
        component.local = assets::decode_local_terrain(*local, project_root);
    }
    component.surface = read_mesh(value, bool(component.local));
    return component;
}

Json write_component(ScriptComponent const& component, project::ObjectAccess const&) {
    auto const source = component.source.generic_u8string();
    return {{"source", std::string(source.begin(), source.end())}};
}

ScriptComponent read_component(std::type_identity<ScriptComponent>, Json const& value, project::ObjectAccess const&) {
    require_fields(value, {"source"});
    auto const& source = value.at("source").get_ref<std::string const&>();
    if (source.find('\0') != std::string::npos) {
        throw std::invalid_argument("Expected a valid script path.");
    }
    return {std::filesystem::path(std::u8string(source.begin(), source.end()))};
}

Json write_component(AnimationPlayerComponent const& player, project::ObjectAccess const&) {
    Json value = Json::object();
    write_asset_fields(value, player);
    value["clip"] = player.clip;
    value["time_seconds"] = player.time_seconds;
    value["speed"] = player.speed;
    value["playing"] = player.playing;
    value["loop"] = player.loop;
    return value;
}

AnimationPlayerComponent read_component(std::type_identity<AnimationPlayerComponent>, Json const& value, project::ObjectAccess const&) {
    require_component_fields<AnimationPlayerComponent>(value, {"clip", "time_seconds", "speed", "playing", "loop"});
    AnimationPlayerComponent player;
    read_asset_fields(value, player);
    if (!player.source) {
        throw std::invalid_argument("An animation player needs an Asset ID for its source.");
    }
    auto const clip = read_unsigned(value.at("clip"));
    if (clip > std::numeric_limits<std::uint32_t>::max()) {
        throw std::invalid_argument("Animation clip index is too large.");
    }
    player.clip = static_cast<std::uint32_t>(clip);
    read_field(value, "time_seconds", player.time_seconds);
    read_field(value, "speed", player.speed);
    read_field(value, "playing", player.playing);
    read_field(value, "loop", player.loop);
    return player;
}

Json write_component(AnimationNodeComponent const& node, project::ObjectAccess const&) {
    Json value = {{"index", node.index}, {"apply_transform", node.apply_transform}};
    if (node.morph_weights) {
        value["weights"] = *node.morph_weights;
    }
    return value;
}

AnimationNodeComponent read_component(std::type_identity<AnimationNodeComponent>, Json const& value, project::ObjectAccess const&) {
    require_fields(value, {"index", "apply_transform", "weights"});
    AnimationNodeComponent node;
    auto const             index = read_unsigned(value.at("index"));
    if (index > std::numeric_limits<std::uint32_t>::max()) {
        throw std::invalid_argument("Animation node index is too large.");
    }
    node.index = static_cast<std::uint32_t>(index);
    read_field(value, "apply_transform", node.apply_transform);
    if (auto const weights = value.find("weights"); weights != value.end()) {
        if (!weights->is_array()) {
            throw std::invalid_argument("Morph weights must be an array.");
        }
        auto& values = node.morph_weights.emplace();
        values.reserve(weights->size());
        for (auto const& weight : *weights) {
            values.push_back(read_number(weight));
        }
    }
    return node;
}

constexpr std::string_view component_path_prefix = "/components/";

struct ComponentPath {
    std::string_view                component;
    std::optional<std::string_view> field;
};

ComponentPath component_path(std::string_view path) {
    path.remove_prefix(component_path_prefix.size());
    auto const separator = path.find('/');
    return {path.substr(0, separator), separator == std::string_view::npos ? std::nullopt : std::optional(path.substr(separator + 1U))};
}

Json write_scene_path(std::vector<SceneEntityKey> const& keys) {
    Json path = Json::array();
    for (auto const& key : keys) {
        path.push_back({{"scene", assets::asset_id_string(key.composition)}, {"entity", key.entity}});
    }
    return path;
}

std::vector<SceneEntityKey> read_scene_path(Json const& path) {
    require_array(path);
    std::vector<SceneEntityKey> keys;
    for (auto const& key : path) {
        require_fields(key, {"scene", "entity"});
        auto const id = read_unsigned(key.at("entity"));
        if (id == 0U || id >= first_inherited_entity_id) {
            throw std::invalid_argument("Scene paths require authored source entity IDs.");
        }
        keys.push_back({read_id(key.at("scene")), id});
    }
    return keys;
}

Json write_address(SceneEntityAddress const& address) { return {{"entity", address.entity}, {"path", write_scene_path(address.path)}}; }

SceneEntityAddress read_address(Json const& value) {
    require_fields(value, {"entity", "path"});
    return {read_unsigned(value.at("entity")), read_scene_path(value.at("path"))};
}

Json write_scene_instance(LinkedSceneInstance const& instance) {
    Json value = {{"source", assets::asset_id_string(instance.source)}};
    if (!instance.overrides.empty()) {
        auto& entries = value["overrides"] = Json::array();
        for (auto const& override : instance.overrides) {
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
            entries.push_back({{"path", write_scene_path(override.path)}, {"properties", std::move(properties)}});
        }
    }
    return value;
}

LinkedSceneInstance read_scene_instance(Json const& value) {
    require_fields(value, {"source", "overrides"});
    LinkedSceneInstance instance{.source = read_id(value.at("source"))};
    if (auto const entries = value.find("overrides"); entries != value.end()) {
        require_array(*entries);
        for (auto const& entry : *entries) {
            require_fields(entry, {"path", "properties"});
            SceneEntityOverride override{.path = read_scene_path(entry.at("path"))};
            if (override.path.empty() || override.path.front().composition != instance.source ||
                std::ranges::any_of(instance.overrides, [&](auto const& previous) { return previous.path == override.path; })) {
                throw std::invalid_argument("Scene override paths must be unique and belong to the source.");
            }
            require_array(entry.at("properties"));
            for (auto const& field : entry.at("properties")) {
                require_fields(field, {"property", "value", "remove"});
                ScenePropertyOverride property{.property = field.at("property").get<std::string>()};
                auto const&           key = property.property;
                if (!(key == "/name" || key == "/position" || key.starts_with("/position/") || key == "/basis" ||
                      key == "/rotation_degrees" || key == "/scale" || key.starts_with(component_path_prefix)) ||
                    std::ranges::contains(override.properties, key, &ScenePropertyOverride::property)) {
                    throw std::invalid_argument("Scene overrides require unique editable property paths.");
                }
                static_cast<void>(Json::json_pointer(key));
                if (key.starts_with(component_path_prefix)) {
                    // Field-level overrides can stay dormant when the source removes a registered component.
                    visit_component(component_path(key).component, [](auto) {});
                }
                bool const has_value = field.contains("value");
                bool const remove = field.value("remove", false);
                if (has_value == remove) {
                    throw std::invalid_argument("A Scene override must contain a value or remove its property.");
                }
                if (has_value) {
                    property.value = field.at("value").dump();
                }
                override.properties.push_back(std::move(property));
            }
            instance.overrides.push_back(std::move(override));
        }
    }
    return instance;
}

Json write_entity(EntityRecord const& entity, project::ObjectAccess const& project_root = {}) {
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
    Json components = Json::object();
    for_each_authored_component([&](auto descriptor) {
        if (auto const& component = entity.components.*descriptor.member) {
            components[descriptor.field] = write_component(*component, project_root);
        }
    });
    if (!components.empty()) {
        value["components"] = std::move(components);
    }
    if (entity.composition) {
        value["scene_instance"] = write_scene_instance(*entity.composition);
    }
    return value;
}

EntityRecord read_entity(Json const& value, project::ObjectAccess const& project_root = {}) {
    require_fields(value, {"id", "name", "parent", "position", "basis", "rotation_degrees", "scale", "components", "scene_instance"});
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
        for (auto const& [kind, data] : components->items()) {
            visit_component(kind, [&](auto descriptor) {
                using T = typename decltype(descriptor)::type;
                entity.components.*descriptor.member = read_component(std::type_identity<T>{}, data, project_root);
            });
        }
    }
    if (auto const instance = value.find("scene_instance"); instance != value.end()) {
        entity.composition = read_scene_instance(*instance);
    }
    return entity;
}

Json write_graph(EntityWorld const& document, project::ObjectAccess const& project_root) {
    Json entities = Json::array();
    for (auto const id : document.entities()) {
        auto const entity = document.record(id);
        entities.push_back(write_entity(entity, project_root));
    }
    Json graph = {{"schema_version", graph_schema_version}, {"next_entity_id", document.next_entity_id}, {"entities", std::move(entities)}};
    if (!document.bindings.empty()) {
        auto& bindings = graph["bindings"] = Json::array();
        for (auto const& binding : document.bindings) {
            bindings.push_back(
                {{"owner", write_address(binding.owner)}, {"field", binding.field}, {"target", write_address(binding.target)}});
        }
    }
    return graph;
}

Json const& graph_entities(Json const& graph) {
    require_fields(graph, {"schema_version", "next_entity_id", "entities", "bindings"});
    auto const version = read_unsigned<unsigned>(graph.at("schema_version"));
    if (version != graph_schema_version) {
        throw std::invalid_argument("Unsupported native graph schema version.");
    }
    auto const& entities = graph.at("entities");
    require_array(entities);
    return entities;
}

void read_graph(Json const& graph, EntityWorld& document, project::ObjectAccess const& project_root) {
    auto const& entities = graph_entities(graph);
    auto const  next = read_unsigned(graph.at("next_entity_id"));
    document.reserve(entities.size());
    for (auto const& entity : entities) {
        auto value = read_entity(entity, project_root);
        if (value.id == 0) {
            throw std::invalid_argument("A saved entity needs a nonzero persistent ID.");
        }
        document.insert(std::move(value));
    }
    // Preserve and validate the authored allocator, rather than silently repairing it.
    document.next_entity_id = next;
    if (auto const bindings = graph.find("bindings"); bindings != graph.end()) {
        require_array(*bindings);
        for (auto const& item : *bindings) {
            require_fields(item, {"owner", "field", "target"});
            document.bindings.push_back(
                {read_address(item.at("owner")), item.at("field").get<std::string>(), read_address(item.at("target"))});
        }
    }
}

void collect_reference(Json const& object, std::string_view key, std::vector<assets::AssetId>& references) {
    if (auto const field = object.find(key); field != object.end()) {
        references.push_back(read_id(*field));
    }
}

template <typename T>
void collect_component_assets(std::type_identity<T>, Json const& value, std::vector<assets::AssetId>& references,
                              std::optional<std::string_view> field = std::nullopt) {
    if (!field) {
        require_object(value);
    }
    for (auto const& [name, member] : AuthoredComponent<T>::asset_fields()) {
        if (!field) {
            collect_reference(value, name, references);
        } else if (*field == name) {
            references.push_back(read_id(value));
        }
    }
}

void collect_terrain_assets(Json const& value, std::vector<assets::AssetId>& references) {
    auto const dependencies = assets::inspect_local_terrain(value);
    references.insert(references.end(), dependencies.begin(), dependencies.end());
}

template <typename Visitor> void visit_materials(Json const& materials, Visitor const& visit) {
    require_object(materials);
    for (auto const& [slot, value] : materials.items()) {
        visit(slot, read_id(value));
    }
}

void collect_materials(Json const& materials, std::vector<assets::AssetId>& references) {
    visit_materials(materials, [&](std::string const&, assets::AssetId material) { references.push_back(material); });
}

void collect_surface_override_assets(Json const& value, std::vector<assets::AssetId>& references, std::optional<std::string_view> field) {
    if (!field) {
        require_object(value);
        collect_reference(value, "mesh", references);
        if (auto const materials = value.find("materials"); materials != value.end()) {
            collect_materials(*materials, references);
        }
    } else if (*field == "mesh" || field->starts_with("materials/")) {
        references.push_back(read_id(value));
    } else if (*field == "materials") {
        collect_materials(value, references);
    }
}

void collect_component_assets(std::type_identity<StaticMeshComponent>, Json const& value, std::vector<assets::AssetId>& references,
                              std::optional<std::string_view> field) {
    collect_surface_override_assets(value, references, field);
}

void collect_component_assets(std::type_identity<TerrainComponent>, Json const& value, std::vector<assets::AssetId>& references,
                              std::optional<std::string_view> field) {
    collect_surface_override_assets(value, references, field);
    if (!field) {
        if (auto const data = value.find("data"); data != value.end()) {
            collect_terrain_assets(*data, references);
        }
    } else if (*field == "data") {
        collect_terrain_assets(value, references);
    }
}

void inspect_mesh_component(Json const& mesh, Json const& entity, GraphReferences& result, bool local = false) {
    require_object(mesh);
    assets::AssetId mesh_id;
    if (local) {
        collect_terrain_assets(mesh.at("data"), result.dependencies);
    } else {
        mesh_id = read_id(mesh.at("mesh"));
        result.dependencies.push_back(mesh_id);
    }
    auto const materials = mesh.find("materials");
    if (materials == mesh.end()) {
        return;
    }
    auto const entity_id = read_unsigned(entity.at("id"));
    visit_materials(*materials, [&](std::string const& slot, assets::AssetId material) {
        result.dependencies.push_back(material);
        if (mesh_id) {
            result.mesh_slots.push_back({.mesh = mesh_id, .slot = slot, .entity = entity_id, .material = material});
        }
    });
}

template <typename T> void inspect_component(std::type_identity<T> type, Json const& value, Json const&, GraphReferences& result) {
    collect_component_assets(type, value, result.dependencies);
}

void inspect_component(std::type_identity<StaticMeshComponent>, Json const& value, Json const& entity, GraphReferences& result) {
    inspect_mesh_component(value, entity, result);
}

void inspect_component(std::type_identity<TerrainComponent>, Json const& value, Json const& entity, GraphReferences& result) {
    inspect_mesh_component(value, entity, result, value.contains("data"));
}

GraphReferences inspect_graph(Json const& graph) {
    GraphReferences result;
    for (auto const& entity : graph_entities(graph)) {
        require_object(entity);
        if (entity.contains("composition")) {
            throw std::invalid_argument("Unsupported Scene instance field.");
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
        for (auto const& [kind, data] : components->items()) {
            visit_component(kind, [&](auto descriptor) {
                using T = typename decltype(descriptor)::type;
                inspect_component(std::type_identity<T>{}, data, entity, result);
            });
        }
    }
    std::ranges::sort(result.dependencies);
    auto const duplicates = std::ranges::unique(result.dependencies);
    static_cast<void>(result.dependencies.erase(duplicates.begin(), duplicates.end()));
    return result;
}

} // namespace

namespace native_graph_json {
document_json::Json encode(EntityWorld const& graph, project::ObjectAccess const& project_root) {
    if (graph.scene_projection) {
        throw std::invalid_argument("Store Scene edits before saving an expanded graph.");
    }
    static_cast<void>(validate_graph(graph));
    return write_graph(graph, project_root);
}

EntityWorld decode(document_json::Json const& value, project::ObjectAccess const& project_root) {
    EntityWorld graph;
    read_graph(value, graph, project_root);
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
    for (auto const& override : instance.overrides) {
        for (auto const& property : override.properties) {
            if (!property.value) {
                continue;
            }
            auto const value = parse_json(*property.value);
            if (!property.property.starts_with(component_path_prefix)) {
                continue;
            }
            auto const path = component_path(property.property);
            visit_component(path.component, [&](auto descriptor) {
                using T = typename decltype(descriptor)::type;
                collect_component_assets(std::type_identity<T>{}, value, references, path.field);
            });
        }
    }
    std::ranges::sort(references);
    auto const duplicates = std::ranges::unique(references);
    references.erase(duplicates.begin(), duplicates.end());
    return references;
}

std::string encode_native_graph(EntityWorld const& graph) { return native_graph_json::encode(graph).dump(); }

EntityWorld decode_native_graph(std::string_view const source) { return native_graph_json::decode(parse_json(source)); }

GraphReferences inspect_native_graph_references(std::string_view const source) { return native_graph_json::inspect(parse_json(source)); }
} // namespace tajs::scene
