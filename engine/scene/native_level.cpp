#include "engine/scene/native_level.h"

#include "engine/scene/components.h"
#include "engine/scene/material_edit.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace tajs::scene {
namespace {

using Json = nlohmann::ordered_json;
using DirectX::XMFLOAT3;
using DirectX::XMFLOAT4X4;

constexpr unsigned schema_version = 1;
constexpr std::string_view level_format = "tajs-level";

void require_object(const Json &value) {
    if (!value.is_object()) throw std::invalid_argument("Expected a JSON object.");
}

void require_array(const Json &value) {
    if (!value.is_array()) throw std::invalid_argument("Expected a JSON array.");
}

template<class Integer = std::uint64_t>
Integer read_unsigned(const Json &value) {
    if (!value.is_number_unsigned() || value.get<std::uint64_t>() > std::numeric_limits<Integer>::max()) {
        throw std::invalid_argument("Expected an unsigned integer in range.");
    }
    return static_cast<Integer>(value.get<std::uint64_t>());
}

float read_number(const Json &value) {
    if (!value.is_number()) throw std::invalid_argument("Expected a number.");
    const auto number = value.get<double>();
    if (!std::isfinite(number) || std::abs(number) > std::numeric_limits<float>::max()) {
        throw std::invalid_argument("Expected a finite number in range.");
    }
    return static_cast<float>(number);
}

template<class Scalar>
void read_field(const Json &object, std::string_view key, Scalar &target) {
    if (const auto field = object.find(key); field != object.end()) {
        if constexpr (std::is_same_v<Scalar, float>) target = read_number(*field);
        else if constexpr (std::is_same_v<Scalar, bool>) target = field->get<bool>();
        else target = read_unsigned<Scalar>(*field);
    }
}

Json write_point(XMFLOAT3 value) {
    return Json::array({value.x, value.y, value.z});
}

XMFLOAT3 read_point(const Json &value) {
    if (!value.is_array() || value.size() != 3) throw std::invalid_argument("Expected three coordinates.");
    return {read_number(value[0]), read_number(value[1]), read_number(value[2])};
}

void read_point_field(const Json &object, std::string_view key, XMFLOAT3 &target) {
    if (const auto field = object.find(key); field != object.end()) target = read_point(*field);
}

void write_basis(Json &object, std::string_view key, const XMFLOAT4X4 &basis) {
    const Json rows = Json::array({write_point({basis._11, basis._12, basis._13}),
                                  write_point({basis._21, basis._22, basis._23}),
                                  write_point({basis._31, basis._32, basis._33})});
    if (rows != Json::array({Json::array({1, 0, 0}), Json::array({0, 1, 0}), Json::array({0, 0, 1})})) {
        object[key] = rows;
    }
}

void read_basis(const Json &object, std::string_view key, XMFLOAT4X4 &basis) {
    const auto value = object.find(key);
    if (value == object.end()) return;
    if (!value->is_array() || value->size() != 3) throw std::invalid_argument("Expected a three-row affine basis.");
    for (unsigned row = 0; row < 3; ++row) {
        const auto point = read_point((*value)[row]);
        basis(row, 0) = point.x;
        basis(row, 1) = point.y;
        basis(row, 2) = point.z;
    }
}

assets::AssetId read_id(const Json &value) {
    const auto id = assets::parse_asset_id(value.get_ref<const std::string &>());
    if (!id) throw std::invalid_argument("Asset references require a nonzero ID.");
    return id;
}

void require_schema(const Json &object) {
    require_object(object);
    if (read_unsigned(object.at("schema_version")) != schema_version) {
        throw std::invalid_argument("Unsupported native level or entity graph schema version.");
    }
}

Json write_camera(const Camera &camera) {
    return {{"position", write_point(camera.position)}, {"yaw_radians", camera.yaw}, {"pitch_radians", camera.pitch},
            {"near_m", camera.near_distance_m}, {"far_m", camera.far_distance_m},
            {"vertical_fov_degrees", camera.vertical_fov_degrees}};
}

Camera read_camera(const Json &value) {
    require_object(value);
    Camera camera;
    read_point_field(value, "position", camera.position);
    read_field(value, "yaw_radians", camera.yaw);
    read_field(value, "pitch_radians", camera.pitch);
    read_field(value, "near_m", camera.near_distance_m);
    read_field(value, "far_m", camera.far_distance_m);
    read_field(value, "vertical_fov_degrees", camera.vertical_fov_degrees);
    return camera;
}

Json write_light(const LightComponent &light) {
    const auto &properties = light.properties;
    const auto kind = light.kind == LightKind::Directional ? "directional" : light.kind == LightKind::Spot ? "spot" : "point";
    return {{"kind", kind}, {"color", write_point(properties.color)}, {"intensity", properties.intensity},
            {"range_m", properties.range}, {"direction", write_point(properties.direction)},
            {"inner_degrees", properties.inner_degrees}, {"outer_degrees", properties.outer_degrees},
            {"shadows", properties.shadows}};
}

LightComponent read_light(const Json &value) {
    require_object(value);
    const auto kind = value.at("kind").get<std::string>();
    LightComponent light;
    if (kind == "directional") light.kind = LightKind::Directional;
    else if (kind == "spot") light.kind = LightKind::Spot;
    else if (kind != "point") throw std::invalid_argument("Unknown light kind.");
    auto &properties = light.properties;
    read_point_field(value, "color", properties.color);
    read_point_field(value, "direction", properties.direction);
    read_field(value, "intensity", properties.intensity);
    read_field(value, "range_m", properties.range);
    read_field(value, "inner_degrees", properties.inner_degrees);
    read_field(value, "outer_degrees", properties.outer_degrees);
    read_field(value, "shadows", properties.shadows);
    return light;
}

Json write_environment(const Environment &environment) {
    if (!environment.source.empty()) throw std::invalid_argument("Import the HDR image as a native environment texture first.");
    Json value = {{"strength", environment.strength}, {"yaw_degrees", environment.yaw_degrees}};
    if (environment.texture) value["texture"] = assets::asset_id_string(environment.texture);
    return value;
}

Environment read_environment(const Json &value) {
    require_object(value);
    Environment environment;
    read_field(value, "strength", environment.strength);
    read_field(value, "yaw_degrees", environment.yaw_degrees);
    if (const auto texture = value.find("texture"); texture != value.end()) environment.texture = read_id(*texture);
    return environment;
}

Json write_collider(const ColliderComponent &collider) {
    using Kind = ColliderComponent::Kind;
    const auto kind = collider.kind == Kind::Mesh ? "mesh" : collider.kind == Kind::Sphere ? "sphere" : "box";
    Json value = {{"kind", kind}, {"dimensions_m", write_point(collider.dimensions_m)}};
    if (collider.mesh) value["mesh"] = assets::asset_id_string(collider.mesh);
    return value;
}

ColliderComponent read_collider(const Json &value) {
    require_object(value);
    using Kind = ColliderComponent::Kind;
    const auto kind = value.at("kind").get<std::string>();
    ColliderComponent collider;
    if (kind == "mesh") collider.kind = Kind::Mesh;
    else if (kind == "sphere") collider.kind = Kind::Sphere;
    else if (kind != "box") throw std::invalid_argument("Unknown collider kind.");
    read_point_field(value, "dimensions_m", collider.dimensions_m);
    if (const auto mesh = value.find("mesh"); mesh != value.end()) collider.mesh = read_id(*mesh);
    return collider;
}

Json write_material_value(const MaterialValue &value) {
    return std::visit([](const auto &typed) -> Json {
        if constexpr (std::is_same_v<std::decay_t<decltype(typed)>, XMFLOAT3>) return write_point(typed);
        else return typed;
    }, value);
}

Json write_inline_material(const SceneObject &entity) {
    Json values = Json::object();
    const assets::SurfaceMaterial defaults;
    for (std::size_t index = 0; index < material_properties.size(); ++index) {
        const auto property = static_cast<MaterialProperty>(index);
        const auto &metadata = material_properties[index];
        if (entity.components.mesh_renderer && !entity.material_overrides.test(index)) continue;
        if (metadata.kind == MaterialPropertyKind::Texture) {
            if (material_texture(entity.material, property).image || !material_texture_source(entity, property).empty()) {
                throw std::invalid_argument("Assign a native material asset before saving an inline image binding.");
            }
            if (entity.material_overrides.test(index)) values[metadata.name] = nullptr;
        } else {
            const auto value = write_material_value(material_property_value(entity.material, property));
            if (entity.material_overrides.test(index) || value != write_material_value(material_property_value(defaults, property))) {
                values[metadata.name] = value;
            }
        }
    }
    return values;
}

void read_inline_material(const Json &values, SceneObject &entity) {
    require_object(values);
    for (const auto &[name, value] : values.items()) {
        const auto match = std::ranges::find(material_properties, name, &MaterialPropertyMetadata::name);
        if (match == material_properties.end()) throw std::invalid_argument(std::format("Unknown material field '{}'.", name));
        const auto property = static_cast<MaterialProperty>(match - material_properties.begin());
        switch (match->kind) {
            case MaterialPropertyKind::Number:
                material_detail::set_value(entity.material, property, read_number(value));
                break;
            case MaterialPropertyKind::Color:
                material_detail::set_value(entity.material, property, read_point(value));
                break;
            case MaterialPropertyKind::Toggle:
                material_detail::set_value(entity.material, property, value.get<bool>());
                break;
            case MaterialPropertyKind::Texture:
                if (!entity.components.mesh_renderer || !value.is_null()) {
                    throw std::invalid_argument("Inline texture values only support explicitly clearing a native binding.");
                }
                break;
        }
        if (entity.components.mesh_renderer) entity.material_overrides.set(material_detail::index(property));
    }
}

Json write_mesh(const SceneObject &entity) {
    const auto &component = *entity.components.mesh_renderer;
    Json value = {{"mesh", assets::asset_id_string(component.mesh)}};
    if (!component.visible) value["visible"] = false;
    if (!component.casts_shadows) value["casts_shadows"] = false;
    if (!component.collision_enabled) value["collision_enabled"] = false;
    write_basis(value, "basis", entity.mesh_basis);
    value["scale"] = write_point(entity.size);
    if (!component.materials.empty()) {
        auto &materials = value["materials"] = Json::object();
        for (const auto &slot : component.materials) materials[slot.slot] = assets::asset_id_string(slot.material);
    }
    const auto overrides = write_inline_material(entity);
    if (!overrides.empty()) value["legacy_material_overrides"] = overrides;
    return value;
}

void read_mesh(const Json &value, SceneObject &entity) {
    require_object(value);
    if (entity.shape != Shape::Group) throw std::invalid_argument("An entity cannot combine legacy geometry with a static mesh.");
    entity.shape = Shape::Mesh;
    auto &component = entity.components.mesh_renderer.emplace();
    component.mesh = read_id(value.at("mesh"));
    read_field(value, "visible", component.visible);
    read_field(value, "casts_shadows", component.casts_shadows);
    read_field(value, "collision_enabled", component.collision_enabled);
    read_basis(value, "basis", entity.mesh_basis);
    read_point_field(value, "scale", entity.size);
    if (const auto materials = value.find("materials"); materials != value.end()) {
        require_object(*materials);
        for (const auto &[slot, id] : materials->items()) component.materials.push_back({slot, read_id(id)});
    }
    if (const auto overrides = value.find("legacy_material_overrides"); overrides != value.end()) {
        read_inline_material(*overrides, entity);
    }
}

Json write_entity(const SceneObject &entity) {
    Json value = {{"id", entity.id}, {"name", entity.name}, {"position", write_point(entity.position)}};
    if (entity.parent) value["parent"] = entity.parent;
    write_basis(value, "basis", entity.local_basis);
    if (entity.shape == Shape::Box || entity.shape == Shape::Column) {
        Json primitive = {{"kind", entity.shape == Shape::Box ? "box" : "column"}, {"size_m", write_point(entity.size)}};
        const auto material = write_inline_material(entity);
        if (!material.empty()) primitive["material"] = material;
        value["legacy_primitive"] = std::move(primitive);
    } else if (is_local_light(entity.shape)) {
        value["legacy_light"] = write_light({entity.shape == Shape::SpotLight ? LightKind::Spot : LightKind::Point, entity.light});
    } else if (entity.shape == Shape::Mesh && !entity.components.mesh_renderer) {
        throw std::invalid_argument("Import source-backed geometry as a native static mesh before saving the level.");
    }
    Json components = Json::object();
    const auto &parts = entity.components;
    if (parts.mesh_renderer) components["static_mesh"] = write_mesh(entity);
    if (parts.light) components["light"] = write_light(*parts.light);
    if (parts.camera) components["camera"] = write_camera(*parts.camera);
    if (parts.environment) components["environment"] = write_environment(*parts.environment);
    if (parts.collider) components["collider"] = write_collider(*parts.collider);
    if (parts.script) {
        const auto source = parts.script->source.generic_u8string();
        components["script"] = {{"source", std::string(source.begin(), source.end())}};
    }
    if (!components.empty()) value["components"] = std::move(components);
    return value;
}

SceneObject read_entity(const Json &value) {
    require_object(value);
    SceneObject entity;
    entity.shape = Shape::Group;
    entity.id = read_unsigned(value.at("id"));
    entity.name = value.value("name", "");
    read_field(value, "parent", entity.parent);
    read_point_field(value, "position", entity.position);
    read_basis(value, "basis", entity.local_basis);
    if (const auto primitive = value.find("legacy_primitive"); primitive != value.end()) {
        require_object(*primitive);
        const auto kind = primitive->at("kind").get<std::string>();
        if (kind == "box") entity.shape = Shape::Box;
        else if (kind == "column") entity.shape = Shape::Column;
        else throw std::invalid_argument("Unknown legacy primitive kind.");
        entity.size = read_point(primitive->at("size_m"));
        if (const auto material = primitive->find("material"); material != primitive->end()) read_inline_material(*material, entity);
    }
    if (const auto legacy = value.find("legacy_light"); legacy != value.end()) {
        const auto light = read_light(*legacy);
        if (entity.shape != Shape::Group || light.kind == LightKind::Directional) {
            throw std::invalid_argument("Expected a point or spot light with no legacy geometry.");
        }
        entity.shape = light.kind == LightKind::Spot ? Shape::SpotLight : Shape::PointLight;
        entity.light = light.properties;
    }
    if (const auto components = value.find("components"); components != value.end()) {
        require_object(*components);
        auto &parts = entity.components;
        for (const auto &[kind, data] : components->items()) {
            if (kind == "static_mesh") read_mesh(data, entity);
            else if (kind == "light") parts.light = read_light(data);
            else if (kind == "camera") parts.camera = read_camera(data);
            else if (kind == "environment") parts.environment = read_environment(data);
            else if (kind == "collider") parts.collider = read_collider(data);
            else if (kind == "script") {
                const auto source = data.at("source").get<std::string>();
                if (source.find('\0') != std::string::npos) throw std::invalid_argument("Expected a valid script path.");
                parts.script = ScriptComponent{std::filesystem::path(std::u8string(source.begin(), source.end()))};
            } else throw std::invalid_argument(std::format("Unknown component '{}'.", kind));
        }
    }
    return entity;
}

using RenderField = std::variant<bool RenderSettings::*, unsigned RenderSettings::*, float RenderSettings::*>;
constexpr std::pair<std::string_view, RenderField> render_fields[] = {
    {"shadow_technique", &RenderSettings::shadow_technique},
    {"ambient_occlusion", &RenderSettings::ambient_occlusion},
    {"screen_reflections", &RenderSettings::screen_reflections},
    {"exposure_ev", &RenderSettings::exposure_ev},
    {"ao_radius_m", &RenderSettings::ao_radius},
    {"ao_intensity", &RenderSettings::ao_intensity},
    {"reflection_range_m", &RenderSettings::reflection_range},
    {"reflection_strength", &RenderSettings::reflection_strength},
    {"shadow_filter_scale", &RenderSettings::shadow_filter_scale},
    {"gpu_frustum_culling", &RenderSettings::gpu_frustum_culling},
    {"reference_samples", &RenderSettings::reference_samples},
    {"reference_bounces", &RenderSettings::reference_bounces},
    {"ray_ambient_occlusion", &RenderSettings::ray_ambient_occlusion},
    {"hybrid_reflections", &RenderSettings::hybrid_reflections},
    {"temporal_antialiasing", &RenderSettings::temporal_antialiasing},
    {"diffuse_probes", &RenderSettings::diffuse_probes},
    {"probe_spacing_m", &RenderSettings::probe_spacing},
    {"probe_radius_m", &RenderSettings::probe_radius},
    {"probe_strength", &RenderSettings::probe_strength},
};
static_assert(std::size(render_fields) == render_setting_count);

Json write_render_settings(const RenderSettingsLayer &settings) {
    Json value = Json::object();
    for (std::size_t index = 0; index < std::size(render_fields); ++index) {
        if (!settings.fields.test(index)) continue;
        const auto &[key, field] = render_fields[index];
        std::visit([&](auto member) { value[key] = settings.values.*member; }, field);
    }
    return value;
}

RenderSettingsLayer read_render_settings(const Json &value) {
    require_object(value);
    RenderSettingsLayer settings;
    for (auto entry = value.begin(); entry != value.end(); ++entry) {
        const auto &key = entry.key();
        const auto field = std::ranges::find_if(render_fields, [&](const auto &entry) { return entry.first == key; });
        if (field == std::end(render_fields)) throw std::invalid_argument("Unknown render setting '" + key + "'.");
        const auto index = static_cast<std::size_t>(field - std::begin(render_fields));
        std::visit([&](auto member) { read_field(value, key, settings.values.*member); }, field->second);
        settings.fields.set(index);
    }
    return settings;
}

void validate_native_document(const SceneDocument &document) {
    validate_scene_metadata(document);
    for (const auto &entity : document.objects) {
        if (!has_geometry(entity.shape)) continue;
        const auto [x, y, z] = entity.size;
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) || x <= 0 || y <= 0 || z <= 0) {
            throw std::invalid_argument("Geometry dimensions and scale must be finite and positive.");
        }
        if (entity.shape == Shape::Mesh) {
            const auto determinant = DirectX::XMVectorGetX(DirectX::XMMatrixDeterminant(mesh_transform(entity)));
            const auto &basis = entity.mesh_basis;
            if (!std::isfinite(determinant) || determinant == 0 || basis._14 || basis._24 || basis._34 ||
                basis._41 || basis._42 || basis._43 || basis._44 != 1) {
                throw std::invalid_argument("A mesh needs a finite, invertible basis without translation.");
            }
        }
    }
}

Json write_graph(const SceneDocument &document) {
    Json entities = Json::array();
    for (const auto &entity : document.objects) entities.push_back(write_entity(entity));
    return {{"schema_version", schema_version}, {"next_entity_id", document.next_entity_id}, {"entities", std::move(entities)}};
}

const Json &graph_entities(const Json &graph) {
    require_schema(graph);
    const auto &entities = graph.at("entities");
    require_array(entities);
    return entities;
}

SceneDocument read_graph(const Json &graph) {
    const auto &entities = graph_entities(graph);
    SceneDocument document;
    document.next_entity_id = read_unsigned(graph.at("next_entity_id"));
    document.objects.reserve(entities.size());
    for (const auto &entity : entities) document.objects.push_back(read_entity(entity));
    return document;
}

Json write_level_settings(const SceneDocument &document) {
    Json value = {{"render", write_render_settings({document.render_settings,
        document.render_overrides.value_or(~RenderSettingMask{})})}};
    if (!document.active_camera) value["legacy_camera"] = write_camera(document.camera);
    if (!document.active_sun) value["legacy_sun"] = {{"direction_to_light", write_point(document.direction_to_light)},
                                                     {"color", write_point(document.directional_color)},
                                                     {"illuminance_lux", document.directional_intensity}};
    if (!document.active_environment && document.environment != Environment{}) {
        value["legacy_environment"] = write_environment(document.environment);
    }
    if (document.active_camera) value["active_camera"] = document.active_camera;
    if (document.active_sun) value["active_sun"] = document.active_sun;
    if (document.active_environment) value["active_environment"] = document.active_environment;
    return value;
}

void read_level_settings(const Json &value, SceneDocument &document) {
    require_object(value);
    if (const auto render = value.find("render"); render != value.end()) {
        auto layer = read_render_settings(*render);
        document.render_settings = layer.values;
        document.render_overrides = layer.fields;
    } else {
        document.render_overrides = RenderSettingMask{};
    }
    if (const auto camera = value.find("legacy_camera"); camera != value.end()) document.camera = read_camera(*camera);
    if (const auto sun = value.find("legacy_sun"); sun != value.end()) {
        require_object(*sun);
        read_point_field(*sun, "direction_to_light", document.direction_to_light);
        read_point_field(*sun, "color", document.directional_color);
        read_field(*sun, "illuminance_lux", document.directional_intensity);
    }
    if (const auto environment = value.find("legacy_environment"); environment != value.end()) {
        document.environment = read_environment(*environment);
    }
    read_field(value, "active_camera", document.active_camera);
    read_field(value, "active_sun", document.active_sun);
    read_field(value, "active_environment", document.active_environment);
}

void collect_reference(const Json &object, std::string_view key, std::vector<assets::AssetId> &references) {
    require_object(object);
    if (const auto field = object.find(key); field != object.end()) references.push_back(read_id(*field));
}

void collect_graph_references(const Json &graph, std::vector<assets::AssetId> &references) {
    for (const auto &entity : graph_entities(graph)) {
        require_object(entity);
        const auto components = entity.find("components");
        if (components == entity.end()) continue;
        require_object(*components);
        if (const auto mesh = components->find("static_mesh"); mesh != components->end()) {
            require_object(*mesh);
            references.push_back(read_id(mesh->at("mesh")));
            if (const auto materials = mesh->find("materials"); materials != mesh->end()) {
                require_object(*materials);
                for (const auto &id : *materials) references.push_back(read_id(id));
            }
        }
        if (const auto environment = components->find("environment"); environment != components->end()) {
            collect_reference(*environment, "texture", references);
        }
        if (const auto collider = components->find("collider"); collider != components->end()) {
            collect_reference(*collider, "mesh", references);
        }
    }
}

void sort_references(std::vector<assets::AssetId> &references) {
    std::ranges::sort(references);
    const auto duplicates = std::ranges::unique(references);
    references.erase(duplicates.begin(), duplicates.end());
}

std::vector<assets::AssetId> level_dependencies(const Json &level) {
    std::vector<assets::AssetId> references;
    const auto &settings = level.at("settings");
    require_object(settings);
    if (const auto environment = settings.find("legacy_environment"); environment != settings.end()) {
        collect_reference(*environment, "texture", references);
    }
    collect_graph_references(level.at("graph"), references);
    sort_references(references);
    return references;
}

NativeLevelMetadata read_header(const Json &level) {
    require_schema(level);
    if (level.at("format").get_ref<const std::string &>() != level_format) {
        throw std::invalid_argument("Expected a TajsEngine level document.");
    }
    const auto revision = read_unsigned(level.at("revision"));
    if (!revision) throw std::invalid_argument("A native level needs a positive revision.");
    return {read_id(level.at("id")), level.at("name").get<std::string>(), revision, {}};
}

Json parse_json(std::string_view source) {
    return Json::parse(source.begin(), source.end());
}

} // namespace

std::string encode_render_settings(const RenderSettingsLayer &layer) {
    SceneDocument validated;
    validated.render_settings = apply_render_settings_layer({}, layer);
    validate_scene_metadata(validated);
    return write_render_settings(layer).dump();
}

RenderSettingsLayer decode_render_settings(std::string_view source) {
    auto layer = read_render_settings(parse_json(source));
    SceneDocument validated;
    validated.render_settings = layer.values;
    validate_scene_metadata(validated);
    return layer;
}

RenderSettings apply_render_settings_layer(RenderSettings base, const RenderSettingsLayer &layer) {
    for (std::size_t index = 0; index < std::size(render_fields); ++index) {
        if (layer.fields.test(index)) {
            std::visit([&](auto field) { base.*field = layer.values.*field; }, render_fields[index].second);
        }
    }
    return base;
}

void set_level_render_settings(SceneDocument &document, const RenderSettings &values) {
    if (document.render_overrides) {
        for (std::size_t index = 0; index < std::size(render_fields); ++index) {
            const bool changed = std::visit([&](auto field) {
                return document.render_settings.*field != values.*field;
            }, render_fields[index].second);
            if (changed) document.render_overrides->set(index);
        }
    }
    document.render_settings = values;
}

std::array<RenderSettingValue, render_setting_count> list_render_settings(const RenderSettings &values) {
    std::array<RenderSettingValue, render_setting_count> result{};
    for (std::size_t index = 0; index < result.size(); ++index) {
        const auto &[key, field] = render_fields[index];
        result[index] = std::visit([&](auto member) { return RenderSettingValue{key, values.*member}; }, field);
    }
    return result;
}

std::string encode_native_level(const NativeLevel &level) {
    if (!level.id || !level.revision) throw std::invalid_argument("A native level needs a nonzero ID and positive revision.");
    validate_native_document(level.document);
    const Json value = {{"format", level_format}, {"schema_version", schema_version}, {"id", assets::asset_id_string(level.id)},
                        {"name", level.name}, {"revision", level.revision}, {"settings", write_level_settings(level.document)},
                        {"graph", write_graph(level.document)}};
    return value.dump(2) + '\n';
}

NativeLevel decode_native_level(std::string_view source) {
    const auto level = parse_json(source);
    auto header = read_header(level);
    auto document = read_graph(level.at("graph"));
    read_level_settings(level.at("settings"), document);
    validate_native_document(document);
    return {header.id, std::move(header.name), header.revision, std::move(document)};
}

NativeLevelMetadata inspect_native_level(std::string_view source) {
    const auto level = parse_json(source);
    auto metadata = read_header(level);
    metadata.dependencies = level_dependencies(level);
    return metadata;
}

std::vector<assets::AssetId> inspect_native_level_dependencies(std::string_view source) {
    return inspect_native_level(source).dependencies;
}

std::string encode_native_graph(const SceneDocument &document) {
    validate_native_document(document);
    return write_graph(document).dump();
}

SceneDocument decode_native_graph(std::string_view source) {
    auto document = read_graph(parse_json(source));
    validate_native_document(document);
    return document;
}

std::vector<assets::AssetId> inspect_native_graph_dependencies(std::string_view source) {
    std::vector<assets::AssetId> references;
    collect_graph_references(parse_json(source), references);
    sort_references(references);
    return references;
}

SceneDocument decode_legacy_composition(std::string_view source) {
    std::istringstream stream{std::string(source)};
    return parse_scene(stream, {}, nullptr, false);
}

} // namespace tajs::scene
