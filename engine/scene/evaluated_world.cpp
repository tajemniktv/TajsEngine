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
            const assets::StaticMeshPrimitive * primitive = nullptr;
            const assets::SurfaceMaterial *     material  = nullptr;
            };

        using ResolvedMaterials = std::unordered_map <assets::AssetId, assets::SurfaceMaterial, assets::AssetIdHash>;

        std::vector <ResolvedPrimitive> resolve_scene_mesh(
                const SceneObject &           entity,
                const assets::AssetDatabase & database,
                ResolvedMaterials &           materials
                )
            {
            const auto & component = *entity . components . static_mesh;
            const auto * record    = database . find(component . mesh);
            const auto * mesh      = record != nullptr ? record -> get <assets::StaticMeshAsset>() : nullptr;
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
            for (const auto & slot : mesh -> slots)
                assignments . push_back(slot . material);
            for (const auto & assignment : component . materials)
                {
                const auto slot = std::ranges::find(mesh -> slots, assignment . slot, &assets::MaterialSlot::identifier);
                if (slot == mesh -> slots . end())
                    {
                    throw std::invalid_argument(
                                                std::format(
                                                            "Entity {} overrides unknown material slot '{}'.",
                                                            entity . id,
                                                            assignment . slot
                                                           )
                                               );
                    }
                assignments[static_cast <std::size_t>(slot - mesh -> slots . begin())] = assignment . material;
                }

            std::vector <ResolvedPrimitive> result;
            result . reserve(mesh -> primitives . size());
            for (const auto & primitive : mesh -> primitives)
                {
                const auto id                = assignments . at(primitive . slot);
                const auto [material, fresh] = materials . try_emplace(id);
                if (fresh && id)
                    material -> second = database . resolve_material(id);
                validate_material_geometry(*primitive . mesh, material -> second);
                result . push_back({&primitive, &material -> second});
                }
            return result;
            }

        void add_section(EvaluatedWorld & world, EvaluatedStaticMeshSection section)
            {
            if (!section . mesh || section . mesh -> indices . empty())
                throw std::invalid_argument("A mesh placement needs triangle geometry.");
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
                const SceneObject &                     object,
                FXMMATRIX                               node_transform,
                const std::vector <ResolvedPrimitive> & primitives
                )
            {
            const auto & component = *object . components . static_mesh;
            if (!component . visible)
                return;
            const auto transform = geometry_transform(component, node_transform);
            XMFLOAT4X4 placement;
            XMStoreFloat4x4(&placement, transform);
            unsigned section = 0U;
            for (const auto & resolved : primitives)
                {
                const auto & primitive = *resolved . primitive;
                add_section(
                            world,
                            {
                            primitive . mesh,
                            placement,
                            *resolved . material,
                            mesh_bounds(*primitive . mesh, transform, primitive . cylindrical_bounds),
                            object . id,
                            section++,
                            primitive . authored_outward_normals,
                            component . casts_shadows
                            }
                           );
                }
            }

        void extract_light(EvaluatedWorld & world, const SceneObject & object, const SceneTransforms & transforms, std::size_t index)
            {
            const auto & component = object . components . light;
            if (!component || component -> kind == LightKind::Directional)
                return;
            const auto kind  = component -> kind;
            auto       light = component -> properties;
            if (kind == LightKind::Spot)
                {
                const auto  local_direction = XMVector3Normalize(XMLoadFloat3(&light . direction));
                const auto  transformed     = XMVector3TransformNormal(local_direction, transforms . world(index));
                const auto  absolute        = XMVectorAbs(transformed);
                const float maximum         = std::max({XMVectorGetX(absolute), XMVectorGetY(absolute), XMVectorGetZ(absolute)});
                if (!std::isfinite(maximum) || maximum == 0.0f)
                    {
                    throw std::invalid_argument("A spotlight's world direction must be finite and nonzero.");
                    }
                XMStoreFloat3(&light . direction, XMVector3Normalize(transformed / maximum));
                }
            world . local_lights . push_back({object . id, kind, transforms . position(index), light});
            }
        } // namespace

    EvaluatedWorld evaluate_world(const LevelDocument & document, const assets::AssetDatabase & database)
        {
        const auto transforms = validate_scene_metadata(document);
        EvaluatedWorld world;
        world . camera = evaluate_scene_camera(document, transforms);
        const auto & active_environment = scene_environment(document);
        world . environment = {active_environment . strength, active_environment . yaw_degrees, active_environment . texture, {}};
        if (active_environment . texture)
            {
            const auto * record  = database . find(active_environment . texture);
            const auto * texture = record != nullptr ? record -> get <assets::EnvironmentTextureAsset>() : nullptr;
            if (texture == nullptr)
                throw std::invalid_argument("An environment needs an Environment Texture asset.");
            world . environment . encoded = {record -> payload_data(), &texture -> encoded};
            }
        world . sun = evaluate_scene_sun(document, transforms);
        XMStoreFloat3(&world . sun . direction_to_light, XMVector3Normalize(XMLoadFloat3(&world . sun . direction_to_light)));
        world . sections . reserve(document . objects . size());
        ResolvedMaterials                                                                          materials;
        std::unordered_map <assets::AssetId, std::vector <ResolvedPrimitive>, assets::AssetIdHash> shared_meshes;
        for (std::size_t index = 0U; index < document . objects . size(); ++index)
            {
            const auto & object = document . objects[index];
            if (const auto & component = object . components . static_mesh)
                {
                if (component -> materials . empty())
                    {
                    auto [entry, fresh] = shared_meshes . try_emplace(component -> mesh);
                    if (fresh)
                        entry -> second = resolve_scene_mesh(object, database, materials);
                    extract_geometry(world, object, transforms . world(index), entry -> second);
                    }
                else
                    {
                    extract_geometry(world, object, transforms . world(index), resolve_scene_mesh(object, database, materials));
                    }
                }
            if (const auto & environment = object . components . environment; environment && environment -> texture &&
                                                                              object . id != document . active_environment)
                {
                const auto * record = database . find(environment -> texture);
                if (record == nullptr || record -> kind() != assets::AssetKind::EnvironmentTexture)
                    {
                    throw std::invalid_argument("An environment needs an Environment Texture asset.");
                    }
                }
            if (const auto & collider = object . components . collider; collider && collider -> mesh)
                {
                const auto * record = database . find(collider -> mesh);
                if (record == nullptr || record -> kind() != assets::AssetKind::StaticMesh)
                    {
                    throw std::invalid_argument("A mesh collider needs a Static Mesh asset.");
                    }
                }
            extract_light(world, object, transforms, index);
            }
        return world;
        }

    Bounds evaluated_bounds(const EvaluatedWorld & world, EntityId entity, XMFLOAT3 position)
        {
        constexpr auto radius = local_light_marker_radius;
        Bounds         bounds{
                {position . x - radius, position . y - radius, position . z - radius},
                {position . x + radius, position . y + radius, position . z + radius}
                };
        bool seen = false;
        for (const auto & section : world . sections)
            {
            if (section . id != entity)
                continue;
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
