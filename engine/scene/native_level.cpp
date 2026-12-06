#include "engine/scene/native_level.h"

#include "engine/scene/components.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <initializer_list>
#include <limits>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace tajs::scene
    {
    namespace
        {
        using Json = nlohmann::ordered_json;
        using DirectX::XMFLOAT3;
        using DirectX::XMFLOAT4X4;

        constexpr unsigned         schema_version = 1U;
        constexpr std::string_view level_format   = "tajs-level";

        void require_object(Json const & value)
            {
            if (!value . is_object())
                {
                throw std::invalid_argument("Expected a JSON object.");
                }
            }

        void require_fields(Json const & value, std::initializer_list <std::string_view> fields)
            {
            require_object(value);
            for (auto field = value . begin(); field != value . end(); ++field)
                {
                if (std::ranges::find(fields, field . key()) == fields . end())
                    {
                    throw std::invalid_argument(std::format("Unknown document field '{}'.", field . key()));
                    }
                }
            }

        void require_array(Json const & value)
            {
            if (!value . is_array())
                {
                throw std::invalid_argument("Expected a JSON array.");
                }
            }

        template <class Integer = std::uint64_t> Integer read_unsigned(Json const & value)
            {
            if (!value . is_number_unsigned() || value . get <std::uint64_t>() > std::numeric_limits <Integer>::max())
                {
                throw std::invalid_argument("Expected an unsigned integer in range.");
                }
            return static_cast <Integer>(value . get <std::uint64_t>());
            }

        float read_number(Json const & value)
            {
            if (!value . is_number())
                {
                throw std::invalid_argument("Expected a number.");
                }
            auto const number = value . get <double>();
            if (!std::isfinite(number) || std::abs(number) > std::numeric_limits <float>::max())
                {
                throw std::invalid_argument("Expected a finite number in range.");
                }
            return static_cast <float>(number);
            }

        template <class Scalar> void read_field(Json const & object, std::string_view key, Scalar & target)
            {
            if (auto const field = object . find(key); field != object . end())
                {
                if constexpr (std::is_same_v <Scalar, float>)
                    {
                    target = read_number(*field);
                    }
                else if constexpr (std::is_same_v <Scalar, bool>)
                    {
                    target = field -> get <bool>();
                    }
                else
                    {
                    target = read_unsigned <Scalar>(*field);
                    }
                }
            }

        Json write_point(XMFLOAT3 value)
            {
            return Json::array({value . x, value . y, value . z});
            }

        XMFLOAT3 read_point(Json const & value)
            {
            if (!value . is_array() || value . size() != 3U)
                {
                throw std::invalid_argument("Expected three coordinates.");
                }
            return {read_number(value[0U]), read_number(value[1U]), read_number(value[2U])};
            }

        void read_point_field(Json const & object, std::string_view key, XMFLOAT3 & target)
            {
            if (auto const field = object . find(key); field != object . end())
                {
                target = read_point(*field);
                }
            }

        void write_basis(Json & object, std::string_view key, XMFLOAT4X4 const & basis)
            {
            Json const rows = Json::array(
                                          {
                                          write_point({basis . _11, basis . _12, basis . _13}),
                                          write_point({basis . _21, basis . _22, basis . _23}),
                                          write_point({basis . _31, basis . _32, basis . _33})
                                          }
                                         );
            if (rows != Json::array({Json::array({1, 0, 0}), Json::array({0, 1, 0}), Json::array({0, 0, 1})}))
                {
                object[key] = rows;
                }
            }

        void read_basis(Json const & object, std::string_view key, XMFLOAT4X4 & basis)
            {
            auto const value = object . find(key);
            if (value == object . end())
                {
                return;
                }
            if (!value -> is_array() || value -> size() != 3U)
                {
                throw std::invalid_argument("Expected a three-row affine basis.");
                }
            for (unsigned row = 0U; row < 3U; ++row)
                {
                auto const point = read_point((*value)[row]);
                basis(row, 0U)    = point . x;
                basis(row, 1U)    = point . y;
                basis(row, 2U)    = point . z;
                }
            }

        assets::AssetId read_id(Json const & value)
            {
            auto const id = assets::parse_asset_id(value . get_ref <std::string const &>());
            if (!id)
                {
                throw std::invalid_argument("Asset references require a nonzero ID.");
                }
            return id;
            }

        void require_schema(Json const & object)
            {
            require_object(object);
            if (read_unsigned(object . at("schema_version")) != schema_version)
                {
                throw std::invalid_argument("Unsupported native level or entity graph schema version.");
                }
            }

        Json write_camera(Camera const & camera)
            {
            return {
                    {"position", write_point(camera . position)},
                    {"yaw_radians", camera . yaw},
                    {"pitch_radians", camera . pitch},
                    {"near_m", camera . near_distance_m},
                    {"far_m", camera . far_distance_m},
                    {"vertical_fov_degrees", camera . vertical_fov_degrees}
                    };
            }

        Camera read_camera(Json const & value)
            {
            require_object(value);
            Camera camera;
            read_point_field(value, "position", camera . position);
            read_field(value, "yaw_radians", camera . yaw);
            read_field(value, "pitch_radians", camera . pitch);
            read_field(value, "near_m", camera . near_distance_m);
            read_field(value, "far_m", camera . far_distance_m);
            read_field(value, "vertical_fov_degrees", camera . vertical_fov_degrees);
            return camera;
            }

        Json write_light(LightComponent const & light)
            {
            auto const & properties = light . properties;
            auto const   kind = light . kind == LightKind::Directional ? "directional" : light . kind == LightKind::Spot ? "spot" : "point";
            return {
                    {"kind", kind},
                    {"color", write_point(properties . color)},
                    {"intensity", properties . intensity},
                    {"range_m", properties . range},
                    {"direction", write_point(properties . direction)},
                    {"inner_degrees", properties . inner_degrees},
                    {"outer_degrees", properties . outer_degrees},
                    {"shadows", properties . shadows}
                    };
            }

        LightComponent read_light(Json const & value)
            {
            require_object(value);
            auto const     kind = value . at("kind") . get <std::string>();
            LightComponent light;
            if (kind == "directional")
                {
                light . kind = LightKind::Directional;
                }
            else if (kind == "spot")
                {
                light . kind = LightKind::Spot;
                }
            else if (kind != "point")
                {
                throw std::invalid_argument("Unknown light kind.");
                }
            auto & properties = light . properties;
            read_point_field(value, "color", properties . color);
            read_point_field(value, "direction", properties . direction);
            read_field(value, "intensity", properties . intensity);
            read_field(value, "range_m", properties . range);
            read_field(value, "inner_degrees", properties . inner_degrees);
            read_field(value, "outer_degrees", properties . outer_degrees);
            read_field(value, "shadows", properties . shadows);
            return light;
            }

        Json write_environment(Environment const & environment)
            {
            Json value = {{"strength", environment . strength}, {"yaw_degrees", environment . yaw_degrees}};
            if (environment . texture)
                {
                value["texture"] = assets::asset_id_string(environment . texture);
                }
            return value;
            }

        Environment read_environment(Json const & value)
            {
            require_fields(value, {"strength", "yaw_degrees", "texture"});
            Environment environment;
            read_field(value, "strength", environment . strength);
            read_field(value, "yaw_degrees", environment . yaw_degrees);
            if (auto const texture = value . find("texture"); texture != value . end())
                {
                environment . texture = read_id(*texture);
                }
            return environment;
            }

        Json write_collider(ColliderComponent const & collider)
            {
            using Kind       = ColliderComponent::Kind;
            auto const kind  = collider . kind == Kind::Mesh ? "mesh" : collider . kind == Kind::Sphere ? "sphere" : "box";
            Json       value = {{"kind", kind}, {"dimensions_m", write_point(collider . dimensions_m)}};
            if (collider . mesh)
                {
                value["mesh"] = assets::asset_id_string(collider . mesh);
                }
            return value;
            }

        ColliderComponent read_collider(Json const & value)
            {
            require_object(value);
            using Kind             = ColliderComponent::Kind;
            auto const        kind = value . at("kind") . get <std::string>();
            ColliderComponent collider;
            if (kind == "mesh")
                {
                collider . kind = Kind::Mesh;
                }
            else if (kind == "sphere")
                {
                collider . kind = Kind::Sphere;
                }
            else if (kind != "box")
                {
                throw std::invalid_argument("Unknown collider kind.");
                }
            read_point_field(value, "dimensions_m", collider . dimensions_m);
            if (auto const mesh = value . find("mesh"); mesh != value . end())
                {
                collider . mesh = read_id(*mesh);
                }
            return collider;
            }

        Json write_mesh(StaticMeshComponent const & component)
            {
            Json value = {{"mesh", assets::asset_id_string(component . mesh)}};
            if (!component . visible)
                {
                value["visible"] = false;
                }
            if (!component . casts_shadows)
                {
                value["casts_shadows"] = false;
                }
            if (!component . collision_enabled)
                {
                value["collision_enabled"] = false;
                }
            write_basis(value, "basis", component . basis);
            value["scale"] = write_point(component . scale);
            if (!component . materials . empty())
                {
                auto & materials = value["materials"] = Json::object();
                for (auto const & slot : component . materials)
                    {
                    materials[slot . slot] = assets::asset_id_string(slot . material);
                    }
                }
            return value;
            }

        StaticMeshComponent read_mesh(Json const & value)
            {
            require_fields(value, {"mesh", "materials", "basis", "scale", "visible", "casts_shadows", "collision_enabled"});
            StaticMeshComponent component;
            component . mesh = read_id(value . at("mesh"));
            read_field(value, "visible", component . visible);
            read_field(value, "casts_shadows", component . casts_shadows);
            read_field(value, "collision_enabled", component . collision_enabled);
            read_basis(value, "basis", component . basis);
            read_point_field(value, "scale", component . scale);
            if (auto const materials = value . find("materials"); materials != value . end())
                {
                require_object(*materials);
                for (auto const & [slot, id] : materials -> items())
                    {
                    component . materials . push_back({.slot = slot, .material = read_id(id)});
                    }
                }
            return component;
            }

        Json write_entity(SceneObject const & entity)
            {
            Json value = {{"id", entity . id}, {"name", entity . name}, {"position", write_point(entity . position)}};
            if (entity . parent != 0U)
                {
                value["parent"] = entity . parent;
                }
            write_basis(value, "basis", entity . local_basis);
            Json         components = Json::object();
            auto const & parts      = entity . components;
            if (parts . static_mesh)
                {
                components["static_mesh"] = write_mesh(*parts . static_mesh);
                }
            if (parts . light)
                {
                components["light"] = write_light(*parts . light);
                }
            if (parts . camera)
                {
                components["camera"] = write_camera(*parts . camera);
                }
            if (parts . environment)
                {
                components["environment"] = write_environment(*parts . environment);
                }
            if (parts . collider)
                {
                components["collider"] = write_collider(*parts . collider);
                }
            if (parts . script)
                {
                auto const source    = parts . script -> source . generic_u8string();
                components["script"] = {{"source", std::string(source . begin(), source . end())}};
                }
            if (!components . empty())
                {
                value["components"] = std::move(components);
                }
            return value;
            }

        SceneObject read_entity(Json const & value)
            {
            require_fields(value, {"id", "name", "parent", "position", "basis", "components"});
            SceneObject entity;
            entity . id   = read_unsigned(value . at("id"));
            entity . name = value . value("name", "");
            read_field(value, "parent", entity . parent);
            read_point_field(value, "position", entity . position);
            read_basis(value, "basis", entity . local_basis);
            if (auto const components = value . find("components"); components != value . end())
                {
                require_object(*components);
                auto & parts = entity . components;
                for (auto const & [kind, data] : components -> items())
                    {
                    if (kind == "static_mesh")
                        {
                        parts . static_mesh = read_mesh(data);
                        }
                    else if (kind == "light")
                        {
                        parts . light = read_light(data);
                        }
                    else if (kind == "camera")
                        {
                        parts . camera = read_camera(data);
                        }
                    else if (kind == "environment")
                        {
                        parts . environment = read_environment(data);
                        }
                    else if (kind == "collider")
                        {
                        parts . collider = read_collider(data);
                        }
                    else if (kind == "script")
                        {
                        auto const source = data . at("source") . get <std::string>();
                        if (source . find('\0') != std::string::npos)
                            {
                            throw std::invalid_argument("Expected a valid script path.");
                            }
                        parts . script = ScriptComponent{std::filesystem::path(std::u8string(source . begin(), source . end()))};
                        }
                    else
                        {
                        throw std::invalid_argument(std::format("Unknown component '{}'.", kind));
                        }
                    }
                }
            return entity;
            }

        Json write_render_settings(RenderSettingsLayer const & settings)
            {
            auto const & schema = render_setting_schema();
            Json         value  = Json::object();
            for (std::size_t index = 0U; index < schema . size(); ++index)
                {
                if (!settings . fields . test(index))
                    {
                    continue;
                    }
                std::visit([&](auto member) { value[schema[index] . key] = settings . values .* member; }, schema[index] . member);
                }
            return value;
            }

        RenderSettingsLayer read_render_settings(Json const & value)
            {
            require_object(value);
            auto const &        schema = render_setting_schema();
            RenderSettingsLayer settings;
            for (auto entry = value . begin(); entry != value . end(); ++entry)
                {
                auto const & key   = entry . key();
                auto const   field = std::ranges::find(schema, key, &RenderSettingDefinition::key);
                if (field == schema . end())
                    {
                    throw std::invalid_argument("Unknown render setting '" + key + "'.");
                    }
                auto const index = static_cast <std::size_t>(field - schema . begin());
                std::visit([&](auto member) { read_field(value, key, settings . values .* member); }, field -> member);
                static_cast <void>(settings . fields . set(index));
                }
            return settings;
            }

        Json write_graph(LevelDocument const & document)
            {
            Json entities = Json::array();
            for (auto const & entity : document . objects)
                {
                entities . push_back(write_entity(entity));
                }
            return {{"schema_version", schema_version}, {"next_entity_id", document . next_entity_id}, {"entities", std::move(entities)}};
            }

        Json const & graph_entities(Json const & graph)
            {
            require_fields(graph, {"schema_version", "next_entity_id", "entities"});
            require_schema(graph);
            auto const & entities = graph . at("entities");
            require_array(entities);
            return entities;
            }

        LevelDocument read_graph(Json const & graph)
            {
            auto const &  entities = graph_entities(graph);
            LevelDocument document;
            document . next_entity_id = read_unsigned(graph . at("next_entity_id"));
            document . objects . reserve(entities . size());
            for (auto const & entity : entities)
                {
                document . objects . push_back(read_entity(entity));
                }
            return document;
            }

        Json write_level_settings(LevelDocument const & document)
            {
            Json value = {
                    {
                    "render",
                    write_render_settings(
                                          {
                                          .values = document . render_settings,
                                          .fields = document . render_overrides
                                          }
                                         )
                    }
                    };
            if (document . active_camera != 0U)
                {
                value["active_camera"] = document . active_camera;
                }
            if (document . active_sun != 0U)
                {
                value["active_sun"] = document . active_sun;
                }
            if (document . active_environment != 0U)
                {
                value["active_environment"] = document . active_environment;
                }
            return value;
            }

        void read_level_settings(Json const & value, LevelDocument & document)
            {
            require_fields(value, {"render", "active_camera", "active_sun", "active_environment"});
            if (auto const render = value . find("render"); render != value . end())
                {
                auto layer                  = read_render_settings(*render);
                document . render_settings  = layer . values;
                document . render_overrides = layer . fields;
                }
            read_field(value, "active_camera", document . active_camera);
            read_field(value, "active_sun", document . active_sun);
            read_field(value, "active_environment", document . active_environment);
            }

        void collect_reference(Json const & object, std::string_view key, std::vector <assets::AssetId> & references)
            {
            require_object(object);
            if (auto const field = object . find(key); field != object . end())
                {
                references . push_back(read_id(*field));
                }
            }

        NativeGraphReferences graph_references(Json const & graph)
            {
            NativeGraphReferences result;
            for (auto const & entity : graph_entities(graph))
                {
                require_object(entity);
                auto const components = entity . find("components");
                if (components == entity . end())
                    {
                    continue;
                    }
                require_object(*components);
                if (auto const mesh = components -> find("static_mesh"); mesh != components -> end())
                    {
                    require_object(*mesh);
                    auto const mesh_id = read_id(mesh -> at("mesh"));
                    result . dependencies . push_back(mesh_id);
                    if (auto const materials = mesh -> find("materials"); materials != mesh -> end())
                        {
                        require_object(*materials);
                        auto const entity_id = read_unsigned(entity . at("id"));
                        for (auto const & [slot, material] : materials -> items())
                            {
                            auto const material_id = read_id(material);
                            result . dependencies . push_back(material_id);
                            result . mesh_slots . push_back({.mesh = mesh_id, .slot = slot, .entity = entity_id, .material = material_id});
                            }
                        }
                    }
                if (auto const environment = components -> find("environment"); environment != components -> end())
                    {
                    collect_reference(*environment, "texture", result . dependencies);
                    }
                if (auto const collider = components -> find("collider"); collider != components -> end())
                    {
                    collect_reference(*collider, "mesh", result . dependencies);
                    }
                }
            std::ranges::sort(result . dependencies);
            auto const duplicates = std::ranges::unique(result . dependencies);
            static_cast <void>(result . dependencies . erase(duplicates . begin(), duplicates . end()));
            return result;
            }

        NativeLevelMetadata read_header(Json const & level)
            {
            require_fields(level, {"format", "schema_version", "id", "name", "revision", "settings", "graph"});
            require_schema(level);
            if (level . at("format") . get_ref <std::string const &>() != level_format)
                {
                throw std::invalid_argument("Expected a TajsEngine level document.");
                }
            auto const revision = read_unsigned(level . at("revision"));
            if (revision == 0U)
                {
                throw std::invalid_argument("A native level needs a positive revision.");
                }
            return {
                    .id = read_id(level . at("id")),
                    .name = level . at("name") . get <std::string>(),
                    .revision = revision,
                    .dependencies = {},
                    .mesh_slots = {}
                    };
            }

        Json parse_json(std::string_view source)
            {
            return Json::parse(source . begin(), source . end());
            }
        } // namespace

    std::string encode_render_settings(RenderSettingsLayer const & layer)
        {
        validate_render_settings(apply_render_settings_layer({}, layer));
        return write_render_settings(layer) . dump();
        }

    RenderSettingsLayer decode_render_settings(std::string_view const source)
        {
        auto const layer = read_render_settings(parse_json(source));
        validate_render_settings(layer . values);
        return layer;
        }

    void set_level_render_settings(LevelDocument & document, RenderSettings const & values)
        {
        validate_render_settings(values);
        auto const & schema = render_setting_schema();
        for (std::size_t index = 0U; index < schema . size(); ++index)
            {
            bool const changed = std::visit(
                                            [&](auto field)
                                                {
                                                return document . render_settings .* field != values .* field;
                                                },
                                            schema[index] . member
                                           );
            if (changed)
                {
                static_cast <void>(document . render_overrides . set(index));
                }
            }
        document . render_settings = values;
        }

    std::string encode_native_level(NativeLevel const & level)
        {
        if (!level . id || level . revision == 0U)
            {
            throw std::invalid_argument("A native level needs a nonzero ID and positive revision.");
            }
        static_cast <void>(validate_scene_metadata(level . document));
        Json const value = {
                {"format", level_format},
                {"schema_version", schema_version},
                {"id", assets::asset_id_string(level . id)},
                {"name", level . name},
                {"revision", level . revision},
                {"settings", write_level_settings(level . document)},
                {"graph", write_graph(level . document)}
                };
        return value . dump(2) + '\n';
        }

    NativeLevel decode_native_level(std::string_view const source)
        {
        auto const level    = parse_json(source);
        auto       header   = read_header(level);
        auto       document = read_graph(level . at("graph"));
        read_level_settings(level . at("settings"), document);
        static_cast <void>(validate_scene_metadata(document));
        return {.id = header . id, .name = std::move(header . name), .revision = header . revision, .document = std::move(document)};
        }

    NativeLevelMetadata inspect_native_level(std::string_view const source)
        {
        auto const level    = parse_json(source);
        auto       metadata = read_header(level);
        require_fields(level . at("settings"), {"render", "active_camera", "active_sun", "active_environment"});
        auto references         = graph_references(level . at("graph"));
        metadata . dependencies = std::move(references . dependencies);
        metadata . mesh_slots   = std::move(references . mesh_slots);
        return metadata;
        }

    std::string encode_native_graph(LevelDocument const & document)
        {
        static_cast <void>(validate_scene_metadata(document));
        return write_graph(document) . dump();
        }

    LevelDocument decode_native_graph(std::string_view const source)
        {
        auto document = read_graph(parse_json(source));
        static_cast <void>(validate_scene_metadata(document));
        return document;
        }

    NativeGraphReferences inspect_native_graph_references(std::string_view const source)
        {
        return graph_references(parse_json(source));
        }
    } // namespace tajs::scene
