#pragma once

#include "engine/scene/components.h"

namespace tajs::scene {
class AnimationSystem;
struct EvaluatedStaticMeshSection {
    std::shared_ptr<assets::MeshAsset const>            mesh;
    DirectX::XMFLOAT4X4                                 transform;
    assets::SurfaceMaterial                             material;
    Bounds                                              bounds;
    EntityId                                            id = 0;
    unsigned                                            primitive = 0;
    bool                                                authored_outward_normals = false;
    bool                                                casts_shadows = true;
    std::shared_ptr<assets::TerrainChunkGeometry const> terrain_lods{};
    float                                               terrain_lod_error_pixels = 0;
};

struct LocalLight : LightProperties {
    DirectX::XMFLOAT3 direction{0.0F, 0.0F, 1.0F};
};

struct EvaluatedLocalLight {
    EntityId          entity = 0;
    LightKind         kind = LightKind::Point;
    DirectX::XMFLOAT3 position{};
    LocalLight        properties;
};

struct EvaluatedEnvironment {
    float                                            strength = 1;
    float                                            yaw_degrees = 0;
    assets::AssetId                                  texture;
    std::shared_ptr<std::vector<std::uint8_t> const> encoded;
    // Inverse orientation excluding the legacy yaw control, in xyzw order.
    std::array<float, 4>                                 world_to_environment{0, 0, 0, 1};
    std::shared_ptr<assets::ImageBasedEnvironment const> image_based{};

    bool operator==(EvaluatedEnvironment const&) const = default;
};

struct RenderWorldSnapshot {
    std::vector<EvaluatedStaticMeshSection> sections;
    std::vector<EvaluatedLocalLight>        local_lights;
    Camera                                  camera;
    EvaluatedEnvironment                    environment;
    DirectionalLight                        sun{.direction_to_light = {0, 1, 0}, .color = {}, .illuminance = 0, .shadows = false};
    Bounds                                  bounds{.min = {-1, -1, -1}, .max = {1, 1, 1}};
};

RenderWorldSnapshot extract_render_world(LevelDocument const& document, assets::AssetDatabase const& database = {},
                                         AnimationSystem* animation = nullptr);
RenderWorldSnapshot extract_render_world(EntityWorld const& graph, assets::AssetDatabase const& database,
                                         AnimationSystem* animation = nullptr);
Bounds evaluated_bounds(RenderWorldSnapshot const& world, EntityId entity, DirectX::XMFLOAT3 position);
} // namespace tajs::scene
