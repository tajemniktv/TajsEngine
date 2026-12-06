#include "engine/scene/evaluated_world.h"

#include "engine/scene/material_edit.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <unordered_map>
#include <stdexcept>
#include <utility>

namespace tajs::scene
    {
    namespace
        {
        using namespace DirectX;

        struct ResolvedPrimitive
            {
            assets::StaticMeshPrimitive const * primitive = nullptr;
            assets::SurfaceMaterial const *     material  = nullptr;
            };

        using ResolvedMaterials = std::unordered_map <assets::AssetId, assets::SurfaceMaterial, assets::AssetIdHash>;

        std::vector <ResolvedPrimitive> resolve_scene_mesh(
                SceneObject const &           entity,
                assets::AssetDatabase const & database,
                ResolvedMaterials &           materials
                )
            {
            auto const & component = *entity . components . static_mesh;
            auto const * record    = database . find(component . mesh);
            auto const * mesh      = record != nullptr ? record -> get <assets::StaticMeshAsset>() : nullptr;
            if (mesh == nullptr)
                {
                throw std::invalid_argument(
                                            std::format(
                                                        "Missing or incompatible Static Mesh asset {}.",
                                                        assets::asset_id_string(component . mesh)
                                                       )
                                           );
                }
            std::vector <assets::AssetId> assignments;
            assignments . reserve(mesh -> slots . size());
            for (auto const & slot : mesh -> slots)
                {
                assignments . push_back(slot . material);
                }
            for (auto const & [slot_id, material] : component . materials)
                {
                auto const slot = std::ranges::find(mesh -> slots, slot_id, &assets::MaterialSlot::identifier);
                if (slot == mesh -> slots . end())
                    {
                    throw std::invalid_argument(
                                                std::format(
                                                            "Entity {} overrides unknown material slot '{}'.",
                                                            entity . id,
                                                            slot_id
                                                           )
                                               );
                    }
                assignments[static_cast <std::size_t>(slot - mesh -> slots . begin())] = material;
                }

            std::vector <ResolvedPrimitive> result;
            result . reserve(mesh -> primitives . size());
            for (auto const & primitive : mesh -> primitives)
                {
                auto const id                = assignments . at(primitive . slot);
                auto const [material, fresh] = materials . try_emplace(id);
                if (fresh && id)
                    {
                    material -> second = database . resolve_material(id);
                    }
                validate_material_geometry(*primitive . mesh, material -> second);
                result . push_back({.primitive = &primitive, .material = &material -> second});
                }
            return result;
            }

        void add_section(EvaluatedWorld & world, EvaluatedStaticMeshSection section)
            {
            if (!section . mesh || section . mesh -> indices . empty())
                {
                throw std::invalid_argument("A mesh placement needs triangle geometry.");
                }
            if (world . sections . empty())
                {
                world . bounds = section . bounds;
                }
            else
                {
                XMStoreFloat3(
                              &world . bounds . min,
                              XMVectorMin(XMLoadFloat3(&world . bounds . min), XMLoadFloat3(&section . bounds . min))
                             );
                XMStoreFloat3(
                              &world . bounds . max,
                              XMVectorMax(XMLoadFloat3(&world . bounds . max), XMLoadFloat3(&section . bounds . max))
                             );
                }
            world . sections . push_back(std::move(section));
            }

        void extract_geometry(
                EvaluatedWorld &                        world,
                SceneObject const &                     object,
                FXMMATRIX                               node_transform,
                std::vector <ResolvedPrimitive> const & primitives
                )
            {
            auto const & component = *object . components . static_mesh;
            if (!component . visible)
                {
                return;
                }
            auto const transform = geometry_transform(component, node_transform);
            XMFLOAT4X4 placement{};
            XMStoreFloat4x4(&placement, transform);
            unsigned section = 0U;
            for (auto const & resolved : primitives)
                {
                auto const & primitive = *resolved . primitive;
                add_section(
                            world,
                            {
                            .mesh = primitive . mesh,
                            .transform = placement,
                            .material = *resolved . material,
                            .bounds = mesh_bounds(*primitive . mesh, transform, primitive . cylindrical_bounds),
                            .id = object . id,
                            .primitive = section++,
                            .authored_outward_normals = primitive . authored_outward_normals,
                            .casts_shadows = component . casts_shadows
                            }
                           );
                }
            }

        void extract_light(EvaluatedWorld & world, SceneObject const & object, SceneTransforms const & transforms, std::size_t const index)
            {
            auto const & component = object . components . light;
            if (!component || component -> kind == LightKind::Directional)
                {
                return;
                }
            auto const kind  = component -> kind;
            auto       light = component -> properties;
            if (kind == LightKind::Spot)
                {
                auto const  local_direction = XMVector3Normalize(XMLoadFloat3(&light . direction));
                auto const  transformed     = XMVector3TransformNormal(local_direction, transforms . world(index));
                auto const  absolute        = XMVectorAbs(transformed);
                float const maximum         = std::max({XMVectorGetX(absolute), XMVectorGetY(absolute), XMVectorGetZ(absolute)});
                if (!std::isfinite(maximum) || maximum == 0.0F)
                    {
                    throw std::invalid_argument("A spotlight's world direction must be finite and nonzero.");
                    }
                XMStoreFloat3(&light . direction, XMVector3Normalize(transformed / maximum));
                }
            world . local_lights . push_back({.entity = object . id, .kind = kind, .position = transforms . position(index), .properties = light});
            }
        } // namespace

    EvaluatedWorld evaluate_world(LevelDocument const & document, assets::AssetDatabase const & database)
        {
        auto const transforms = validate_scene_metadata(document);
        EvaluatedWorld world;
        world . camera = evaluate_scene_camera(document, transforms);
        auto const & active_environment = scene_environment(document);
        world . environment = {
                .strength = active_environment . strength,
                .yaw_degrees = active_environment . yaw_degrees,
                .texture = active_environment . texture,
                .encoded = {}
                };
        if (active_environment . texture)
            {
            auto const * record  = database . find(active_environment . texture);
            auto const * texture = record != nullptr ? record -> get <assets::EnvironmentTextureAsset>() : nullptr;
            if (texture == nullptr)
                {
                throw std::invalid_argument("An environment needs an Environment Texture asset.");
                }
            world . environment . encoded = {record -> payload_data(), &texture -> encoded};
            }
        world . sun = evaluate_scene_sun(document, transforms);
        XMStoreFloat3(&world . sun . direction_to_light, XMVector3Normalize(XMLoadFloat3(&world . sun . direction_to_light)));
        world . sections . reserve(document . objects . size());
        ResolvedMaterials                                                                          materials;
        std::unordered_map <assets::AssetId, std::vector <ResolvedPrimitive>, assets::AssetIdHash> shared_meshes;
        for (std::size_t index = 0U; index < document . objects . size(); ++index)
            {
            auto const & object = document . objects[index];
            if (auto const & component = object . components . static_mesh)
                {
                if (component -> materials . empty())
                    {
                    auto [entry, fresh] = shared_meshes . try_emplace(component -> mesh);
                    if (fresh)
                        {
                        entry -> second = resolve_scene_mesh(object, database, materials);
                        }
                    extract_geometry(world, object, transforms . world(index), entry -> second);
                    }
                else
                    {
                    extract_geometry(world, object, transforms . world(index), resolve_scene_mesh(object, database, materials));
                    }
                }
            if (auto const & environment = object . components . environment; environment && environment -> texture &&
                                                                              object . id != document . active_environment)
                {
                if (auto const * record = database . find(environment -> texture);
                    record == nullptr || record -> kind() != assets::AssetKind::EnvironmentTexture)
                    {
                    throw std::invalid_argument("An environment needs an Environment Texture asset.");
                    }
                }
            if (auto const & collider = object . components . collider; collider && collider -> mesh)
                {
                if (auto const * record = database . find(collider -> mesh);
                    record == nullptr || record -> kind() != assets::AssetKind::StaticMesh)
                    {
                    throw std::invalid_argument("A mesh collider needs a Static Mesh asset.");
                    }
                }
            extract_light(world, object, transforms, index);
            }
        return world;
        }

    Bounds evaluated_bounds(EvaluatedWorld const & world, EntityId const entity, XMFLOAT3 position)
        {
        constexpr auto radius = local_light_marker_radius;
        Bounds         bounds{
                .min = {position . x - radius, position . y - radius, position . z - radius},
                .max = {position . x + radius, position . y + radius, position . z + radius}
                };
        bool seen = false;
        for (auto const & section : world . sections)
            {
            if (section . id != entity)
                {
                continue;
                }
            if (!seen)
                {
                bounds = section . bounds;
                seen   = true;
                }
            else
                {
                XMStoreFloat3(&bounds . min, XMVectorMin(XMLoadFloat3(&bounds . min), XMLoadFloat3(&section . bounds . min)));
                XMStoreFloat3(&bounds . max, XMVectorMax(XMLoadFloat3(&bounds . max), XMLoadFloat3(&section . bounds . max)));
                }
            }
        return bounds;
        }
    } // namespace tajs::scene
