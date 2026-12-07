#include "engine/entity_graph/native_graph.h"
#include "engine/entity_graph/native_graph_json.h"

#include <utility>

namespace tajs::scene {
namespace {
using namespace document_json;
using DirectX::XMFLOAT3;
using DirectX::XMFLOAT4X4;

constexpr unsigned graph_schema_version = 2U;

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
    return {{"near_m", camera.near_distance_m}, {"far_m", camera.far_distance_m}, {"vertical_fov_degrees", camera.vertical_fov_degrees}};
}

CameraComponent read_camera(Json const& value) {
    require_fields(value, {"near_m", "far_m", "vertical_fov_degrees"});
    CameraComponent camera;
    read_field(value, "near_m", camera.near_distance_m);
    read_field(value, "far_m", camera.far_distance_m);
    read_field(value, "vertical_fov_degrees", camera.vertical_fov_degrees);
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
    if (environment.texture) {
        value["texture"] = assets::asset_id_string(environment.texture);
    }
    return value;
}

Environment read_environment(Json const& value) {
    require_fields(value, {"strength", "yaw_degrees", "texture"});
    Environment environment;
    read_field(value, "strength", environment.strength);
    read_field(value, "yaw_degrees", environment.yaw_degrees);
    if (auto const texture = value.find("texture"); texture != value.end()) {
        environment.texture = read_id(*texture);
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
    Json value = {{"mesh", assets::asset_id_string(component.mesh)}};
    if (!component.visible) {
        value["visible"] = false;
    }
    if (!component.casts_shadows) {
        value["casts_shadows"] = false;
    }
    if (!component.collision_enabled) {
        value["collision_enabled"] = false;
    }
    if (!component.materials.empty()) {
        auto& materials = value["materials"] = Json::object();
        for (auto const& slot : component.materials) {
            materials[slot.slot] = assets::asset_id_string(slot.material);
        }
    }
    return value;
}

StaticMeshComponent read_mesh(Json const& value) {
    require_fields(value, {"mesh", "materials", "visible", "casts_shadows", "collision_enabled"});
    StaticMeshComponent component;
    component.mesh = read_id(value.at("mesh"));
    read_field(value, "visible", component.visible);
    read_field(value, "casts_shadows", component.casts_shadows);
    read_field(value, "collision_enabled", component.collision_enabled);
    if (auto const materials = value.find("materials"); materials != value.end()) {
        require_object(*materials);
        for (auto const& [slot, id] : materials->items()) {
            component.materials.push_back({.slot = slot, .material = read_id(id)});
        }
    }
    return component;
}

Json write_entity(EntityRecord const& entity) {
    Json value = {{"id", entity.id}, {"name", entity.name}, {"position", write_point(entity.position)}};
    if (entity.parent != 0U) {
        value["parent"] = entity.parent;
    }
    write_basis(value, "basis", entity.local_basis);
    if (entity.authored_rotation_degrees) {
        value["rotation_degrees"] = write_point(*entity.authored_rotation_degrees);
    }
    Json        components = Json::object();
    auto const& parts = entity.components;
    if (parts.static_mesh) {
        components["static_mesh"] = write_mesh(*parts.static_mesh);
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
    if (!components.empty()) {
        value["components"] = std::move(components);
    }
    return value;
}

EntityRecord read_entity(Json const& value) {
    require_fields(value, {"id", "name", "parent", "position", "basis", "rotation_degrees", "components"});
    EntityRecord entity;
    entity.id = read_unsigned(value.at("id"));
    entity.name = value.value("name", "");
    read_field(value, "parent", entity.parent);
    read_point_field(value, "position", entity.position);
    read_basis(value, "basis", entity.local_basis);
    if (auto const rotation = value.find("rotation_degrees"); rotation != value.end()) {
        entity.authored_rotation_degrees = read_point(*rotation);
    }
    if (auto const components = value.find("components"); components != value.end()) {
        require_object(*components);
        auto& parts = entity.components;
        for (auto const& [kind, data] : components->items()) {
            if (kind == "static_mesh") {
                parts.static_mesh = read_mesh(data);
            } else if (kind == "light") {
                parts.light = read_light(data);
            } else if (kind == "camera") {
                parts.camera = read_camera(data);
            } else if (kind == "environment") {
                parts.environment = read_environment(data);
            } else if (kind == "collider") {
                parts.collider = read_collider(data);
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
    return entity;
}

Json write_graph(EntityGraph const& document) {
    Json entities = Json::array();
    for (auto const& entity : document.objects) {
        entities.push_back(write_entity(entity));
    }
    return {{"schema_version", graph_schema_version}, {"next_entity_id", document.next_entity_id}, {"entities", std::move(entities)}};
}

Json const& graph_entities(Json const& graph) {
    require_fields(graph, {"schema_version", "next_entity_id", "entities"});
    if (read_unsigned<unsigned>(graph.at("schema_version")) != graph_schema_version) {
        throw std::invalid_argument("Unsupported native graph schema version.");
    }
    auto const& entities = graph.at("entities");
    require_array(entities);
    return entities;
}

void read_graph(Json const& graph, EntityGraph& document) {
    auto const& entities = graph_entities(graph);
    document.next_entity_id = read_unsigned(graph.at("next_entity_id"));
    document.objects.reserve(entities.size());
    for (auto const& entity : entities) {
        document.objects.push_back(read_entity(entity));
    }
}

void collect_reference(Json const& object, std::string_view key, std::vector<assets::AssetId>& references) {
    require_object(object);
    if (auto const field = object.find(key); field != object.end()) {
        references.push_back(read_id(*field));
    }
}

GraphReferences inspect_graph(Json const& graph) {
    GraphReferences result;
    for (auto const& entity : graph_entities(graph)) {
        require_object(entity);
        auto const components = entity.find("components");
        if (components == entity.end()) {
            continue;
        }
        require_object(*components);
        if (auto const mesh = components->find("static_mesh"); mesh != components->end()) {
            require_object(*mesh);
            auto const mesh_id = read_id(mesh->at("mesh"));
            result.dependencies.push_back(mesh_id);
            if (auto const materials = mesh->find("materials"); materials != mesh->end()) {
                require_object(*materials);
                auto const entity_id = read_unsigned(entity.at("id"));
                for (auto const& [slot, material] : materials->items()) {
                    auto const material_id = read_id(material);
                    result.dependencies.push_back(material_id);
                    result.mesh_slots.push_back({.mesh = mesh_id, .slot = slot, .entity = entity_id, .material = material_id});
                }
            }
        }
        if (auto const environment = components->find("environment"); environment != components->end()) {
            collect_reference(*environment, "texture", result.dependencies);
        }
        if (auto const collider = components->find("collider"); collider != components->end()) {
            collect_reference(*collider, "mesh", result.dependencies);
        }
    }
    std::ranges::sort(result.dependencies);
    auto const duplicates = std::ranges::unique(result.dependencies);
    static_cast<void>(result.dependencies.erase(duplicates.begin(), duplicates.end()));
    return result;
}

} // namespace

namespace native_graph_json {
document_json::Json encode(EntityGraph const& graph) {
    static_cast<void>(validate_graph(graph));
    return write_graph(graph);
}

EntityGraph decode(document_json::Json const& value) {
    EntityGraph graph;
    read_graph(value, graph);
    static_cast<void>(validate_graph(graph));
    return graph;
}

GraphReferences inspect(document_json::Json const& value) { return inspect_graph(value); }
} // namespace native_graph_json

std::string encode_native_graph(EntityGraph const& graph) { return native_graph_json::encode(graph).dump(); }

EntityGraph decode_native_graph(std::string_view const source) { return native_graph_json::decode(parse_json(source)); }

GraphReferences inspect_native_graph_references(std::string_view const source) { return native_graph_json::inspect(parse_json(source)); }
} // namespace tajs::scene
