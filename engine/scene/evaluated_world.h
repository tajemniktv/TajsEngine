#pragma once

#include "engine/scene/components.h"

namespace tajs::scene {

struct EvaluatedStaticMeshSection {
    std::shared_ptr<const assets::MeshAsset> mesh;
    DirectX::XMFLOAT4X4 transform;
    assets::SurfaceMaterial material;
    Bounds bounds;
    EntityId id = 0;
    unsigned primitive = 0;
    bool authored_outward_normals = false;
    bool casts_shadows = true;
};

struct EvaluatedLocalLight {
    EntityId entity = 0;
    LightKind kind = LightKind::Point;
    DirectX::XMFLOAT3 position{};
    LocalLight properties;
};

struct EvaluatedWorld {
    std::vector<EvaluatedStaticMeshSection> sections;
    std::vector<EvaluatedLocalLight> local_lights;
    Camera camera;
    Environment environment;
    DirectionalLight sun{{0, 1, 0}, {}, 0, false};
    Bounds bounds{{-1, -1, -1}, {1, 1, 1}};
};

// Resolves transforms and placement data after authored asset references have been bound.
EvaluatedWorld evaluate_world(const SceneDocument &document);
EvaluatedWorld evaluate_world(const SceneDocument &document, const SceneTransforms &transforms);

} // namespace tajs::scene
