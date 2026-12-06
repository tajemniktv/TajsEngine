#pragma once

#include "engine/scene/components.h"

namespace tajs::scene
    {
    struct EvaluatedStaticMeshSection
        {
        std::shared_ptr <assets::MeshAsset const> mesh;
        DirectX::XMFLOAT4X4                       transform;
        assets::SurfaceMaterial                   material;
        Bounds                                    bounds;
        EntityId                                  id                       = 0;
        unsigned                                  primitive                = 0;
        bool                                      authored_outward_normals = false;
        bool                                      casts_shadows            = true;
        };

    struct EvaluatedLocalLight
        {
        EntityId          entity = 0;
        LightKind         kind   = LightKind::Point;
        DirectX::XMFLOAT3 position{};
        LocalLight        properties;
        };

    struct EvaluatedEnvironment
        {
        float                                              strength    = 1;
        float                                              yaw_degrees = 0;
        assets::AssetId                                    texture;
        std::shared_ptr <std::vector <std::uint8_t> const> encoded;

        bool operator==(EvaluatedEnvironment const &) const = default;
        };

    struct EvaluatedWorld
        {
        std::vector <EvaluatedStaticMeshSection> sections;
        std::vector <EvaluatedLocalLight>        local_lights;
        Camera                                   camera;
        EvaluatedEnvironment                     environment;
        DirectionalLight                         sun{.direction_to_light = {0, 1, 0}, .color = {}, .illuminance = 0, .shadows = false};
        Bounds                                   bounds{.min = {-1, -1, -1}, .max = {1, 1, 1}};
        };

    EvaluatedWorld evaluate_world(LevelDocument const & document, assets::AssetDatabase const & database = {});
    Bounds         evaluated_bounds(EvaluatedWorld const & world, EntityId entity, DirectX::XMFLOAT3 position);
    } // namespace tajs::scene
