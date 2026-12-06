#include "engine/scene/components.h"
#include "engine/scene/native_level.h"
#include "engine/scene/evaluated_world.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

namespace tajs::scene
    {
    namespace
        {
        using namespace DirectX;

        SceneObject * find_entity(LevelDocument & document, EntityId const id)
            {
            auto const found = std::ranges::find(document . objects, id, &SceneObject::id);
            return id != 0U && found != document . objects . end() ? &*found : nullptr;
            }

        SceneObject const & require_entity(LevelDocument const & document, EntityId id)
            {
            auto const found = std::ranges::find(document . objects, id, &SceneObject::id);
            if (id == 0U || found == document . objects . end())
                {
                throw std::invalid_argument(std::format("Scene entity {} was not found.", id));
                }
            return *found;
            }

        bool valid_point(XMFLOAT3 point)
            {
            return std::isfinite(point . x) && std::isfinite(point . y) && std::isfinite(point . z);
            }

        XMVECTOR normalized_direction(FXMVECTOR vector)
            {
            XMFLOAT3 components{};
            XMStoreFloat3(&components, vector);
            auto const extent = std::max({std::abs(components . x), std::abs(components . y), std::abs(components . z)});
            if (extent == 0.0F || !valid_point(components))
                {
                throw std::invalid_argument("Entity transform produces an invalid direction.");
                }
            return XMVector3Normalize(vector / extent);
            }

        void validate_camera_component(Camera const & camera)
            {
            validate_camera_clip(camera);
            if (!valid_point(camera . position) || !std::isfinite(camera . yaw) || !std::isfinite(camera . pitch))
                {
                throw std::invalid_argument("Camera component offsets must be finite.");
                }
            }

        template <typename Document, typename Component> auto active_component(
                Document &                                    document,
                EntityId                                      id,
                std::optional <Component> EntityComponents::* field
                )
            {
            auto found    = std::ranges::find(document . objects, id, &SceneObject::id);
            using Pointer = decltype(std::addressof(*(found -> components .* field)));
            if (id == 0U || found == document . objects . end() || !(found -> components .* field))
                {
                return Pointer{};
                }
            return std::addressof(*(found -> components .* field));
            }
        } // namespace

    EntityId place_mesh(LevelDocument & document, assets::AssetId const mesh, std::string name, XMFLOAT3 position, EntityId const parent)
        {
        if (!mesh || !valid_point(position))
            {
            throw std::invalid_argument("A mesh placement needs an asset ID and a finite position.");
            }
        if (parent != 0U)
            {
            static_cast <void>(require_entity(document, parent));
            }
        SceneObject entity;
        entity . name                     = std::move(name);
        entity . position                 = position;
        entity . parent                   = parent;
        entity . components . static_mesh = StaticMeshComponent{.mesh = mesh, .materials = {}};
        entity . id                       = allocate_entity_id(document);
        return document . objects . emplace_back(std::move(entity)) . id;
        }

    void set_material_slot(LevelDocument & document, EntityId const entity, std::string_view const slot, assets::AssetId const material)
        {
        auto * object = find_entity(document, entity);
        if (object == nullptr || !object -> components . static_mesh || slot . empty())
            {
            throw std::invalid_argument("A material assignment needs a Static Mesh component and a named slot.");
            }
        auto &     overrides = object -> components . static_mesh -> materials;
        auto const found     = std::ranges::find(overrides, slot, &MaterialSlotOverride::slot);
        if (!material)
            {
            if (found != overrides . end())
                {
                static_cast <void>(overrides . erase(found));
                }
            }
        else if (found == overrides . end())
            {
            overrides . push_back({.slot = std::string(slot), .material = material});
            }
        else
            {
            found -> material = material;
            }
        }

    void validate_components(LevelDocument const & document)
        {
        for (auto const & entity : document . objects)
            {
            auto const & parts = entity . components;
            if (parts . static_mesh)
                {
                auto const & component = *parts . static_mesh;
                if (!component . mesh || !valid_point(component . scale) || component . scale . x <= 0.0F ||
                    component . scale . y <= 0.0F || component . scale . z <= 0.0F)
                    {
                    throw std::invalid_argument("A static mesh requires an asset ID and finite, positive placement scale.");
                    }
                auto const & basis = component . basis;
                if (auto const determinant = XMVectorGetX(XMMatrixDeterminant(XMLoadFloat4x4(&basis)));
                    !std::isfinite(determinant) || determinant == 0.0F ||
                    basis . _14 != 0.0F || basis . _24 != 0.0F || basis . _34 != 0.0F ||
                    basis . _41 != 0.0F || basis . _42 != 0.0F || basis . _43 != 0.0F || basis . _44 != 1.0F)
                    {
                    throw std::invalid_argument("A static mesh requires an invertible affine basis without translation.");
                    }
                std::unordered_set <std::string_view> slots;
                for (auto const & override : parts . static_mesh -> materials)
                    {
                    if (override . slot . empty() || !override . material || !slots . insert(override . slot) . second)
                        {
                        throw std::invalid_argument("Material overrides must name unique slots and valid asset IDs.");
                        }
                    }
                }
            if (parts . light)
                {
                validate_light(parts . light -> kind, parts . light -> properties);
                }
            if (parts . camera)
                {
                validate_camera_component(*parts . camera);
                }
            if (parts . environment)
                {
                validate_environment(*parts . environment);
                }
            if (parts . collider)
                {
                auto const & collider = *parts . collider;
                auto const   size     = collider . dimensions_m;
                if (!valid_point(size) || size . x <= 0.0F || size . y <= 0.0F || size . z <= 0.0F ||
                    collider . kind > ColliderComponent::Kind::Mesh || (
                        collider . kind == ColliderComponent::Kind::Mesh && !collider . mesh))
                    {
                    throw std::invalid_argument("A collider needs a valid shape and positive dimensions.");
                    }
                }
            if (parts . script && parts . script -> source . empty())
                {
                throw std::invalid_argument("A script component needs a source path.");
                }
            }
        if (document . active_camera != 0U && !require_entity(document, document . active_camera) . components . camera)
            {
            throw std::invalid_argument("The active camera entity needs a camera component.");
            }
        if (document . active_environment != 0U && !require_entity(document, document . active_environment) . components . environment)
            {
            throw std::invalid_argument("The active environment entity needs an environment component.");
            }
        if (document . active_sun != 0U)
            {
            if (auto const & light = require_entity(document, document . active_sun) . components . light;
                !light || light -> kind != LightKind::Directional)
                {
                throw std::invalid_argument("The active sun entity needs a directional light component.");
                }
            }
        }

    std::vector <assets::AssetId> entity_asset_references(SceneObject const & entity)
        {
        std::vector <assets::AssetId> references;
        auto const &                  parts = entity . components;
        if (parts . static_mesh)
            {
            references . push_back(parts . static_mesh -> mesh);
            for (auto const & override : parts . static_mesh -> materials)
                {
                references . push_back(override . material);
                }
            }
        if (parts . environment && parts . environment -> texture)
            {
            references . push_back(parts . environment -> texture);
            }
        if (parts . collider && parts . collider -> mesh)
            {
            references . push_back(parts . collider -> mesh);
            }
        std::ranges::sort(references);
        auto const unique = std::ranges::unique(references);
        static_cast <void>(references . erase(unique . begin(), unique . end()));
        return references;
        }

    std::vector <assets::AssetId> scene_asset_references(LevelDocument const & document)
        {
        std::vector <assets::AssetId> references;
        for (auto const & entity : document . objects)
            {
            auto const used = entity_asset_references(entity);
            static_cast <void>(references . insert(references . end(), used . begin(), used . end()));
            }
        std::ranges::sort(references);
        auto const unique = std::ranges::unique(references);
        static_cast <void>(references . erase(unique . begin(), unique . end()));
        return references;
        }

    Camera evaluate_scene_camera(LevelDocument const & document)
        {
        if (document . active_camera == 0U)
            {
            return {};
            }
        return evaluate_scene_camera(document, SceneTransforms(document));
        }

    Camera evaluate_scene_camera(LevelDocument const & document, SceneTransforms const & transforms)
        {
        if (document . active_camera == 0U)
            {
            return {};
            }
        auto const & entity = require_entity(document, document . active_camera);
        auto         camera = entity . components . camera . value();
        auto const   world  = transforms . world(static_cast <std::size_t>(&entity - document . objects . data()));
        XMStoreFloat3(&camera . position, XMVector3TransformCoord(XMLoadFloat3(&camera . position), world));
        if (!valid_point(camera . position))
            {
            throw std::invalid_argument("Entity transform produces an invalid camera position.");
            }
        auto const forward = normalized_direction(XMVector3TransformNormal(camera . forward(), world));
        camera . yaw   = 0.0F;
        camera . pitch = 0.0F;
        camera . turn(std::atan2(XMVectorGetX(forward), XMVectorGetZ(forward)), std::asin(std::clamp(XMVectorGetY(forward), -1.F, 1.F)));
        return camera;
        }

    Camera * authored_camera(LevelDocument & document)
        {
        return active_component(document, document . active_camera, &EntityComponents::camera);
        }

    Camera const * authored_camera(LevelDocument const & document)
        {
        return active_component(document, document . active_camera, &EntityComponents::camera);
        }

    LightComponent * authored_sun(LevelDocument & document)
        {
        return active_component(document, document . active_sun, &EntityComponents::light);
        }

    LightComponent const * authored_sun(LevelDocument const & document)
        {
        return active_component(document, document . active_sun, &EntityComponents::light);
        }

    Environment * authored_environment(LevelDocument & document)
        {
        return active_component(document, document . active_environment, &EntityComponents::environment);
        }

    Environment const * authored_environment(LevelDocument const & document)
        {
        return active_component(document, document . active_environment, &EntityComponents::environment);
        }

    Environment const & scene_environment(LevelDocument const & document)
        {
        static constexpr Environment empty{};
        auto const * environment = authored_environment(document);
        return environment != nullptr ? *environment : empty;
        }

    DirectionalLight evaluate_scene_sun(LevelDocument const & document, SceneTransforms const & transforms)
        {
        if (document . active_sun == 0U)
            {
            return {.direction_to_light = {0.0F, 1.0F, 0.0F}, .color = {}, .illuminance = 0.0F, .shadows = false};
            }
        auto const &     entity = require_entity(document, document . active_sun);
        auto const &     light  = entity . components . light . value() . properties;
        auto const       world  = transforms . world(static_cast <std::size_t>(&entity - document . objects . data()));
        DirectionalLight result{.direction_to_light = {}, .color = light . color, .illuminance = light . intensity, .shadows = light . shadows};
        auto const       local = normalized_direction(XMLoadFloat3(&light . direction));
        XMStoreFloat3(&result . direction_to_light, -normalized_direction(XMVector3TransformNormal(local, world)));
        return result;
        }

    assets::CompositionAsset capture_composition(LevelDocument const & document, EntityId const root)
        {
        static_cast <void>(require_entity(document, root));
        std::unordered_multimap <EntityId, EntityId> children;
        for (auto const & entity : document . objects)
            {
            static_cast <void>(children . emplace(entity . parent, entity . id));
            }
        std::unordered_set <EntityId> included{root};
        std::vector <EntityId>        pending{root};
        while (!pending . empty())
            {
            auto const id = pending . back();
            pending . pop_back();
            auto const [first, last] = children . equal_range(id);
            for (auto child = first; child != last; ++child)
                {
                if (!included . insert(child -> second) . second)
                    {
                    throw std::invalid_argument("Cannot capture a cyclic hierarchy.");
                    }
                pending . push_back(child -> second);
                }
            }
        LevelDocument composition;
        composition . next_entity_id = document . next_entity_id;
        composition . objects . reserve(included . size());
        for (auto const & entity : document . objects)
            {
            if (!included . contains(entity . id))
                {
                continue;
                }
            auto & entry = composition . objects . emplace_back(entity);
            if (entry . id == root)
                {
                entry . parent   = 0U;
                entry . position = {};
                }
            }
        return {.graph = encode_native_graph(composition), .references = scene_asset_references(composition)};
        }

    std::vector <EntityId> instantiate_composition(
            LevelDocument &                  document,
            assets::CompositionAsset const & composition,
            assets::AssetDatabase const &    database,
            EntityId const                   parent,
            XMFLOAT3                         offset
            )
        {
        if (!valid_point(offset))
            {
            throw std::invalid_argument("A composition placement needs a finite offset.");
            }
        if (parent != 0U)
            {
            static_cast <void>(require_entity(document, parent));
            }
        auto parsed = decode_native_graph(composition . graph);
        if (parsed . objects . empty())
            {
            throw std::invalid_argument("A reusable composition needs at least one entity.");
            }
        auto references = composition . references;
        std::ranges::sort(references);
        if (scene_asset_references(parsed) != references)
            {
            throw std::invalid_argument("Composition dependency metadata does not match its entity references.");
            }
        static_cast <void>(evaluate_world(parsed, database));
        auto                                    next = document . next_entity_id;
        std::unordered_map <EntityId, EntityId> remapping;
        std::vector <EntityId>                  roots;
        for (auto const & entity : parsed . objects)
            {
            if (next == 0U || next == std::numeric_limits <EntityId>::max())
                {
                throw std::overflow_error("Scene entity IDs exhausted.");
                }
            static_cast <void>(remapping . emplace(entity . id, next++));
            }
        for (auto & entity : parsed . objects)
            {
            entity . id = remapping . at(entity . id);
            if (entity . parent != 0U)
                {
                entity . parent = remapping . at(entity . parent);
                }
            else
                {
                entity . parent   = parent;
                entity . position = {
                        entity . position . x + offset . x,
                        entity . position . y + offset . y,
                        entity . position . z + offset . z
                        };
                if (!valid_point(entity . position))
                    {
                    throw std::overflow_error("Composition placement is outside the scene coordinate range.");
                    }
                roots . push_back(entity . id);
                }
            }
        document . objects . reserve(document . objects . size() + parsed . objects . size());
        for (auto & entity : parsed . objects)
            {
            document . objects . push_back(std::move(entity));
            }
        document . next_entity_id = next;
        return roots;
        }
    } // namespace tajs::scene
