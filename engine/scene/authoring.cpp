#include "engine/scene/authoring.h"

#include "engine/scene/material_properties.h"
#include "engine/scene/components.h"
#include "engine/scene/primitive_authoring.h"
#include "engine/scene/native_level.h"
#include "engine/platform/image.h"
#include <cwchar>
#include "engine/scene/units.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <stdexcept>

namespace tajs::scene
    {
    namespace
        {
        SceneObject & find_entity(LevelDocument & document, EntityId const entity)
            {
            auto const found = std::ranges::find(document . objects, entity, &SceneObject::id);
            if (entity == 0U || found == document . objects . end())
                {
                throw std::invalid_argument("The scene has no entity with the requested ID.");
                }
            return *found;
            }

        float & axis(DirectX::XMFLOAT3 & vector, unsigned const component)
            {
            switch (component)
                {
                case 0U:
                    return vector . x;
                case 1U:
                    return vector . y;
                case 2U:
                    return vector . z;
                default:
                    throw std::invalid_argument("This property has three components.");
                }
            }

        float number(std::string_view text)
            {
            constexpr std::string_view whitespace = " \t\r\n";
            auto const                 first      = text . find_first_not_of(whitespace);
            if (first == std::string_view::npos)
                {
                throw std::invalid_argument("Enter a number for this property.");
                }
            text = text . substr(first, text . find_last_not_of(whitespace) - first + 1U);
            if (text . starts_with('+') && text . size() > 1U && text[1U] != '-')
                {
                text . remove_prefix(1U);
                }
            auto const end = text . data() + text . size();
            float      result{};
            if (auto const [parsed, error] = std::from_chars(text . data(), end, result);
                error != std::errc{} || parsed != end || !std::isfinite(result))
                {
                throw std::invalid_argument("Enter a finite number for this property.");
                }
            return result;
            }

        float material_number(MaterialPropertyMetadata const & metadata, std::string_view const value)
            {
            return metadata . unit == MaterialPropertyUnit::Meters ? parse_distance_meters(value) : number(value);
            }

        DirectX::XMFLOAT3 color(std::string_view value)
            {
            auto const first  = value . find(',');
            auto const second = first == std::string_view::npos ? std::string_view::npos : value . find(',', first + 1U);
            if (second == std::string_view::npos || value . find(',', second + 1U) != std::string_view::npos)
                {
                throw std::invalid_argument("Enter three linear RGB channels separated by commas.");
                }
            return {
                    number(value . substr(0U, first)),
                    number(value . substr(first + 1U, second - first - 1U)),
                    number(value . substr(second + 1U))
                    };
            }
        } // namespace

    MaterialValue parse_material_parameter(MaterialProperty const property, std::string_view const value)
        {
        switch (auto const & metadata = material_property_metadata(property); metadata . kind)
            {
            case MaterialPropertyKind::Number:
                return material_number(metadata, value);
            case MaterialPropertyKind::Color:
                return color(value);
            case MaterialPropertyKind::Toggle:
                if (value != "true" && value != "false")
                    {
                    throw std::invalid_argument("Enter true or false for this property.");
                    }
                return value == "true";
            case MaterialPropertyKind::Texture:
                throw std::invalid_argument("Select a texture binding for this property.");
            }
        throw std::invalid_argument("Unknown material property type.");
        }

    bool set_entity_name(LevelDocument & document, EntityId const entity, std::string_view const name)
        {
        if (name . find_first_of("\r\n") != std::string_view::npos || name . find('\0') != std::string_view::npos)
            {
            throw std::invalid_argument("An entity name must fit on one line.");
            }
        auto & current = find_entity(document, entity) . name;
        if (current == name)
            {
            return false;
            }
        current = name;
        return true;
        }

    bool set_local_position_component(LevelDocument & document, EntityId const entity, unsigned const component, std::string_view const distance)
        {
        auto const position = parse_distance_meters(distance);
        auto &     current  = axis(find_entity(document, entity) . position, component);
        if (current == position)
            {
            return false;
            }
        current = position;
        return true;
        }

    bool apply_property_edit(LevelDocument & document, PropertyEdit const & edit)
        {
        if (auto const mesh_property = std::ranges::find(static_mesh_properties, edit . property, &StaticMeshProperty::key);
            mesh_property != static_mesh_properties . end())
            {
            auto & mesh = find_entity(document, edit . entity) . components . static_mesh;
            if (!mesh . has_value())
                {
                throw std::invalid_argument("Select an entity with a Static Mesh Component.");
                }
            if (edit . value && *edit . value != "true" && *edit . value != "false")
                {
                throw std::invalid_argument("Enter true or false for this property.");
                }
            bool const requested = edit . value ? *edit . value == "true" : mesh_property -> default_value;
            auto &     current   = (*mesh) .* mesh_property -> field;
            if (current == requested)
                {
                return false;
                }
            current = requested;
            return true;
            }
        if (edit . value)
            {
            auto const & value = *edit . value;
            if (edit . property == "name")
                {
                return set_entity_name(document, edit . entity, value);
                }
            if (auto const component = std::ranges::find(local_position_properties, edit . property);
                component != local_position_properties . end())
                {
                return set_local_position_component(
                                                    document,
                                                    edit . entity,
                                                    static_cast <unsigned>(component - local_position_properties . begin()),
                                                    value
                                                   );
                }
            if (auto const rotation = std::ranges::find(local_rotation_properties, edit . property);
                rotation != local_rotation_properties . end())
                {
                return set_local_rotation_axis(
                                               document,
                                               edit . entity,
                                               static_cast <unsigned>(rotation - local_rotation_properties . begin()),
                                               number(value)
                                              );
                }
            if (auto const scale = std::ranges::find(local_scale_properties, edit . property);
                scale != local_scale_properties . end())
                {
                return set_local_scale_axis(
                                            document,
                                            edit . entity,
                                            static_cast <unsigned>(scale - local_scale_properties . begin()),
                                            number(value)
                                           );
                }
            auto & entity = find_entity(document, edit . entity);
            if (auto const scale = std::ranges::find(mesh_scale_properties, edit . property);
                scale != mesh_scale_properties . end() && entity . components . static_mesh)
                {
                float const next = number(value);
                if (next <= 0.0F)
                    {
                    throw std::invalid_argument("Scale must be greater than zero.");
                    }
                auto & target = axis(
                                     entity . components . static_mesh -> scale,
                                     static_cast <unsigned>(scale - mesh_scale_properties . begin())
                                    );
                if (target == next)
                    {
                    return false;
                    }
                target = next;
                return true;
                }
            if (entity . components . light && edit . property . starts_with("light."))
                {
                auto       staged    = *entity . components . light;
                auto const channel   = std::ranges::find(light_color_properties, edit . property);
                auto const direction = std::ranges::find(light_direction_properties, edit . property);
                if (edit . property == "light.casts_shadows")
                    {
                    if (value != "true" && value != "false")
                        {
                        throw std::invalid_argument("Expected true or false.");
                        }
                    staged . properties . shadows = value == "true";
                    }
                else
                    {
                    float * target = nullptr;
                    if (channel != light_color_properties . end())
                        {
                        target = &axis(staged . properties . color, static_cast <unsigned>(channel - light_color_properties . begin()));
                        }
                    else if (direction != light_direction_properties . end() && staged . kind != LightKind::Point)
                        {
                        target = &axis(
                                       staged . properties . direction,
                                       static_cast <unsigned>(direction - light_direction_properties . begin())
                                      );
                        }
                    else if (edit . property == "light.intensity")
                        {
                        target = &staged . properties . intensity;
                        }
                    else if (edit . property == "light.range" && staged . kind != LightKind::Directional)
                        {
                        target = &staged . properties . range;
                        }
                    else if (edit . property == "light.inner_angle" && staged . kind == LightKind::Spot)
                        {
                        target = &staged . properties . inner_degrees;
                        }
                    else if (edit . property == "light.outer_angle" && staged . kind == LightKind::Spot)
                        {
                        target = &staged . properties . outer_degrees;
                        }
                    if (target == nullptr)
                        {
                        throw std::invalid_argument("This light does not expose that property.");
                        }
                    float const next = edit . property == "light.range" ? parse_distance_meters(value) : number(value);
                    if (*target == next)
                        {
                        return false;
                        }
                    *target = next;
                    }
                auto draft                                             = document;
                find_entity(draft, edit . entity) . components . light = staged;
                validate_components(draft);
                entity . components . light = staged;
                return true;
                }
            }
        throw std::invalid_argument(
                                    std::format(
                                                "Unsupported property {} '{}'.",
                                                edit . value ? "edit for" : "reset for",
                                                edit . property
                                               )
                                   );
        }

    bool apply_property_edits(LevelDocument & document, std::span <PropertyEdit const> edits)
        {
        if (edits . empty())
            {
            return false;
            }
        auto staged  = document;
        bool changed = false;
        for (auto const & edit : edits)
            {
            try
                {
                if (apply_property_edit(staged, edit))
                    {
                    changed = true;
                    }
                }
            catch (std::exception const & error)
                {
                throw std::invalid_argument(std::format("Entity {} property '{}': {}", edit . entity, edit . property, error . what()));
                }
            }
        if (changed)
            {
            document = std::move(staged);
            }
        return changed;
        }

    EntityId create_entity(
            LevelDocument &         document,
            assets::AssetDatabase & database,
            EntityTemplate          kind,
            DirectX::XMFLOAT3       position
            )
        {
        constexpr std::array names{"Group", "Box", "Column", "Point Light", "Spotlight"};
        if (!std::isfinite(position . x) || !std::isfinite(position . y) || !std::isfinite(position . z))
            {
            throw std::invalid_argument("Entity position must be finite.");
            }
        SceneObject entity;
        entity . name     = names . at(static_cast <unsigned>(kind));
        entity . position = position;
        if (kind == EntityTemplate::Box || kind == EntityTemplate::Column)
            {
            bool const column = kind == EntityTemplate::Column;
            static_cast <void>(entity . components . static_mesh . emplace());
            entity . components . static_mesh -> mesh = ensure_primitive_asset(
                                                                               database,
                                                                               column ?
                                                                                   assets::PrimitiveKind::Column :
                                                                                   assets::PrimitiveKind::Box
                                                                              );
            if (column)
                {
                entity . components . static_mesh -> scale = {.5F, 1.8F, .5F};
                }
            }
        else if (kind == EntityTemplate::PointLight || kind == EntityTemplate::SpotLight)
            {
            entity . components . light = LightComponent{.kind = kind == EntityTemplate::SpotLight ? LightKind::Spot : LightKind::Point, .properties = {}};
            }
        entity . id = allocate_entity_id(document);
        return document . objects . emplace_back(std::move(entity)) . id;
        }

    EntityId place_asset(
            LevelDocument &               document,
            assets::AssetDatabase const & database,
            assets::AssetId               id,
            DirectX::XMFLOAT3             position
            )
        {
        auto const * record = database . find(id);
        if (record == nullptr)
            {
            throw std::invalid_argument("Unknown asset ID.");
            }
        if (record -> kind() == assets::AssetKind::StaticMesh)
            {
            return place_mesh(document, id, record -> name, position);
            }
        if (auto const * composition = record -> get <assets::CompositionAsset>())
            {
            if (auto const roots = instantiate_composition(document, *composition, database, 0U, position); !roots . empty())
                {
                return roots . front();
                }
            }
        throw std::invalid_argument("Select a Static Mesh, Scene, or Blueprint to place.");
        }

    void set_level_camera(LevelDocument & document, Camera camera)
        {
        validate_camera_clip(camera);
        if (auto * active = authored_camera(document))
            {
            using namespace DirectX;
            SceneTransforms const transforms(document);
            auto const            inverse = XMMatrixInverse(nullptr, transforms . world(*transforms . index(document . active_camera)));
            auto const            forward = XMVector3Normalize(XMVector3TransformNormal(camera . forward(), inverse));
            XMStoreFloat3(&camera . position, XMVector3TransformCoord(XMLoadFloat3(&camera . position), inverse));
            camera . yaw   = 0.0F;
            camera . pitch = 0.0F;
            camera . turn(
                          std::atan2(XMVectorGetX(forward), XMVectorGetZ(forward)),
                          std::asin(std::clamp(XMVectorGetY(forward), -1.F, 1.F))
                         );
            *active = camera;
            }
        else
            {
            SceneObject entity;
            entity . name                = "Camera";
            entity . id                  = allocate_entity_id(document);
            entity . components . camera = camera;
            document . active_camera     = entity . id;
            document . objects . push_back(std::move(entity));
            }
        }

    void set_level_environment(LevelDocument & document, assets::AssetDatabase const & database, Environment environment)
        {
        validate_environment(environment);
        if (environment . texture)
            {
            if (auto const * record = database . find(environment . texture);
                record == nullptr || record -> kind() != assets::AssetKind::EnvironmentTexture)
                {
                throw std::invalid_argument("Select an environment texture asset.");
                }
            }
        if (auto * active = authored_environment(document))
            {
            *active = environment;
            }
        else if (environment != Environment{})
            {
            SceneObject entity;
            entity . name                     = "Environment";
            entity . id                       = allocate_entity_id(document);
            entity . components . environment = environment;
            document . active_environment     = entity . id;
            document . objects . push_back(std::move(entity));
            }
        }

    void set_camera_clip(LevelDocument & document, bool const near_plane, float const meters)
        {
        auto camera = evaluate_scene_camera(document);
        if (auto const * active = authored_camera(document))
            {
            camera = *active;
            }
        (near_plane ? camera . near_distance_m : camera . far_distance_m) = meters;
        validate_camera_clip(camera);
        if (auto * active = authored_camera(document))
            {
            *active = camera;
            }
        else
            {
            set_level_camera(document, camera);
            }
        }

    void reset_level_settings(LevelDocument & document, RenderSettings const & defaults)
        {
        document . render_settings  = defaults;
        document . render_overrides = RenderSettingMask{};
        if (auto * environment = authored_environment(document))
            {
            *environment = {};
            }
        if (auto * camera = authored_camera(document))
            {
            camera -> near_distance_m = Camera::near_clip;
            camera -> far_distance_m  = Camera::far_clip;
            }
        }

    AssetEditResult apply_asset_edit(LevelDocument & document, assets::AssetDatabase & database, AssetEdit const & edit)
        {
        using enum AssetOperation;
        auto const * record = database . find(edit . asset);
        if (record == nullptr && edit . operation != Create && edit . operation != AssignMaterial)
            {
            throw std::invalid_argument("Unknown asset ID.");
            }
        AssetEditResult result{.selected = edit . asset};
        auto const      value = edit . value . value_or("");
        switch (edit . operation)
            {
            case Create:
                if (edit . kind == assets::AssetKind::Material)
                    {
                    result . selected = database . create(value, assets::MaterialAsset{}, L"Materials");
                    }
                else if (edit . kind == assets::AssetKind::MaterialInstance)
                    {
                    result . selected = database . create(value, assets::MaterialInstanceAsset{.parent = edit . reference}, L"Materials");
                    }
                else if (edit . kind == assets::AssetKind::Composition)
                    {
                    auto composition   = capture_composition(document, edit . entity);
                    composition . role = edit . role;
                    result . selected  = database . create(
                                                          value,
                                                          std::move(composition),
                                                          edit . role == assets::CompositionRole::Scene ? L"Scenes" : L"Blueprints"
                                                         );
                    }
                else
                    {
                    throw std::invalid_argument("Import meshes and textures from source.");
                    }
                break;
            case Duplicate:
                result . selected = database . duplicate(edit . asset, value);
                break;
            case Rename:
                database . rename(edit . asset, value);
                break;
            case Move:
                {
                auto const folder = std::u8string(value . begin(), value . end());
                database . move(edit . asset, std::filesystem::path(folder));
                break;
                }
            case Delete:
                if (std::ranges::contains(scene_asset_references(document), edit . asset))
                    {
                    throw std::invalid_argument("Remove the asset's level references before deleting it.");
                    }
                database . erase(edit . asset);
                result . selected = {};
                break;
            case UpdateComposition:
                {
                auto const * previous = record -> get <assets::CompositionAsset>();
                if (previous == nullptr)
                    {
                    throw std::invalid_argument("Select a Blueprint or Scene.");
                    }
                auto composition   = capture_composition(document, edit . entity);
                composition . role = previous -> role;
                database . replace(edit . asset, std::move(composition));
                break;
                }
            case CreateSlotInstance:
            case AssignMaterial:
                {
                auto const * component   = &find_entity(document, edit . entity) . components . static_mesh;
                auto const * mesh_record = *component ? database . find((*component) -> mesh) : nullptr;
                auto const * mesh        = mesh_record != nullptr ? mesh_record -> get <assets::StaticMeshAsset>() : nullptr;
                if (mesh == nullptr)
                    {
                    throw std::invalid_argument("Select an entity with a Static Mesh Component.");
                    }
                auto const & slot = edit . property . empty() ? mesh -> slots . at(edit . slot) . identifier() : edit . property;
                if (std::ranges::find(mesh -> slots, slot, &assets::MaterialSlot::identifier) == mesh -> slots . end())
                    {
                    throw std::invalid_argument("The material slot is missing.");
                    }
                auto material = edit . asset;
                if (material && (record == nullptr || (record -> kind() != assets::AssetKind::Material &&
                                             record -> kind() != assets::AssetKind::MaterialInstance)))
                    {
                    throw std::invalid_argument("Select a Material or Material Instance for the slot.");
                    }
                if (edit . operation == CreateSlotInstance)
                    {
                    material          = database . create(value, assets::MaterialInstanceAsset{.parent = edit . asset}, L"Materials");
                    result . selected = material;
                    }
                set_material_slot(document, edit . entity, slot, material);
                result . level_changed = true;
                result . affects_world = true;
                break;
                }
            case SetMaterialParent:
                {
                auto const * asset = record -> get <assets::MaterialInstanceAsset>();
                if (asset == nullptr)
                    {
                    throw std::runtime_error("Select a material instance.");
                    }
                auto instance     = *asset;
                instance . parent = edit . reference;
                database . replace(edit . asset, std::move(instance));
                result . affects_world = true;
                break;
                }
            case SetMaterialParameter:
                result . changed = database . set_material_parameter(
                                                                     edit . asset,
                                                                     edit . property,
                                                                     edit . value ? std::optional <std::string_view>(value) : std::nullopt
                                                                    );
                result . affects_world = true;
                break;
            case SetMaterialTexture:
                {
                auto const binding = edit . texture ?
                                         edit . texture :
                                         edit . value ?
                                             std::optional(assets::AssetTextureBinding{.texture = edit . reference}) :
                                             std::nullopt;
                database . set_material_texture(edit . asset, edit . property, binding);
                result . affects_world = true;
                break;
                }
            case SetMeshSlotMaterial:
                {
                auto const * asset = record -> get <assets::StaticMeshAsset>();
                if (asset == nullptr)
                    {
                    throw std::runtime_error("Select a static mesh.");
                    }
                auto mesh                                 = *asset;
                mesh . slots . at(edit . slot) . material = edit . reference;
                database . replace(edit . asset, std::move(mesh));
                result . affects_world = true;
                break;
                }
            case SetMeshCollision:
                {
                auto const * asset = record -> get <assets::StaticMeshAsset>();
                if (asset == nullptr || edit . slot > static_cast <unsigned>(assets::SharedCollision::MeshTriangles))
                    {
                    throw std::runtime_error("Select a mesh and a collision mode.");
                    }
                auto const mode = static_cast <assets::SharedCollision>(edit . slot);
                if (asset -> collision == mode)
                    {
                    return {.selected = edit . asset, .changed = false};
                    }
                auto mesh        = *asset;
                mesh . collision = mode;
                database . replace(edit . asset, std::move(mesh));
                break;
                }
            case SetMeshBuildSetting:
                {
                auto const * asset = record -> get <assets::StaticMeshAsset>();
                if (asset == nullptr)
                    {
                    throw std::invalid_argument("Select a Static Mesh asset.");
                    }
                auto mesh = *asset;
                if (edit . property == "geometry.weld_vertices")
                    {
                    if (edit . value && value != "true" && value != "false")
                        {
                        throw std::invalid_argument("Enter true or false.");
                        }
                    bool const weld = value == "true";
                    if (weld == mesh . weld_vertices)
                        {
                        return {.selected = edit . asset, .changed = false};
                        }
                    mesh . weld_vertices = weld;
                    }
                else if (edit . property == "collision.bounds_padding_m")
                    {
                    auto const padding = edit . value ? parse_distance_meters(value) : 0.F;
                    if (padding == mesh . collision_padding_m)
                        {
                        return {.selected = edit . asset, .changed = false};
                        }
                    mesh . collision_padding_m = padding;
                    }
                else
                    {
                    throw std::invalid_argument("Unknown mesh build setting.");
                    }
                database . replace(edit . asset, std::move(mesh));
                break;
                }
            case SetTextureColorSpace:
            case SetTextureCompression:
            case SetTextureMipmaps:
                {
                auto const * asset = record -> get <assets::Texture2DAsset>();
                if (asset == nullptr)
                    {
                    throw std::runtime_error("Select a Texture 2D asset.");
                    }
                auto texture = *asset;
                if (edit . operation == SetTextureColorSpace)
                    {
                    if (value == "srgb")
                        {
                        texture . color_space = assets::TextureColorSpace::SRgb;
                        }
                    else if (value == "linear")
                        {
                        texture . color_space = assets::TextureColorSpace::Linear;
                        }
                    else if (value == "automatic")
                        {
                        texture . color_space = assets::TextureColorSpace::Automatic;
                        }
                    else
                        {
                        throw std::invalid_argument("Expected automatic, srgb, or linear.");
                        }
                    }
                else if (edit . operation == SetTextureCompression)
                    {
                    using enum assets::TextureCompression;
                    if (value == "none")
                        {
                        texture . compression = None;
                        }
                    else if (value == "bc1")
                        {
                        texture . compression = BC1;
                        }
                    else if (value == "bc3")
                        {
                        texture . compression = BC3;
                        }
                    else if (value == "bc5")
                        {
                        texture . compression = BC5;
                        }
                    else if (value == "bc7")
                        {
                        texture . compression = BC7;
                        }
                    else
                        {
                        throw std::invalid_argument("Expected none, bc1, bc3, bc5, or bc7.");
                        }
                    if (texture . compression != None)
                        {
                        if (auto const [width, height] = platform::texture_image_dimensions(texture . image -> encoded);
                            width % 4U != 0U || height % 4U != 0U)
                            {
                            throw std::invalid_argument("Block compression needs width and height divisible by four.");
                            }
                        if (texture . compression == BC5 && texture . color_space == assets::TextureColorSpace::SRgb)
                            {
                            throw std::invalid_argument("BC5 needs a linear or automatic color space.");
                            }
                        }
                    }
                else if (value == "true" || value == "false")
                    {
                    texture . generate_mips = value == "true";
                    }
                else
                    {
                    throw std::invalid_argument("Mip generation expects true or false.");
                    }
                if (texture . compression == assets::TextureCompression::BC5 && texture . color_space == assets::TextureColorSpace::SRgb)
                    {
                    throw std::invalid_argument("BC5 needs a linear or automatic color space.");
                    }
                database . replace(edit . asset, std::move(texture));
                result . affects_world = true;
                break;
                }
            }
        return result;
        }
    } // namespace tajs::scene
