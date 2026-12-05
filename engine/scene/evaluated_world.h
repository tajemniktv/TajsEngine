#pragma once

#include "engine/scene/components.h"

namespace tajs::scene
    {
    struct EvaluatedStaticMeshSection
        {
        std::shared_ptr <const assets::MeshAsset> mesh;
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
        std::shared_ptr <const std::vector <std::uint8_t>> encoded;

        bool operator==(const EvaluatedEnvironment &) const = default;
        };

    struct EvaluatedWorld
        {
        std::vector <EvaluatedStaticMeshSection> sections;
        std::vector <EvaluatedLocalLight>        local_lights;
        Camera                                   camera;
        EvaluatedEnvironment                     environment;
        DirectionalLight                         sun{{0, 1, 0}, {}, 0, false};
        Bounds                                   bounds{{-1, -1, -1}, {1, 1, 1}};
        };

    EvaluatedWorld evaluate_world(const LevelDocument & document, const assets::AssetDatabase & database = {});
    Bounds         evaluated_bounds(const EvaluatedWorld & world, EntityId entity, DirectX::XMFLOAT3 position);
    } // namespace tajs::scene
