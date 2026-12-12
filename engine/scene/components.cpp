#include "engine/scene/components.h"
#include "engine/scene/document_validation.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <stdexcept>

namespace tajs::scene {
namespace {
using namespace DirectX;

bool valid_point(XMFLOAT3 point) { return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z); }

Camera evaluate_camera(CameraComponent const& optics, FXMMATRIX world, CameraClipping clipping) {
    Camera camera{.near_distance_m = optics.inherit_clipping ? clipping.near_distance_m : optics.near_distance_m,
                  .far_distance_m = optics.inherit_clipping ? clipping.far_distance_m : optics.far_distance_m,
                  .vertical_fov_degrees = optics.vertical_fov_degrees,
                  .projection_kind = optics.projection_kind,
                  .aspect_ratio = optics.aspect_ratio,
                  .orthographic_width_m = optics.orthographic_width_m,
                  .orthographic_height_m = optics.orthographic_height_m,
                  .medium_absorption = optics.medium_absorption,
                  .medium_scattering = optics.medium_scattering,
                  .medium_anisotropy = optics.medium_anisotropy,
                  .aperture_f_number = optics.aperture_f_number};
    validate_camera_clip(camera);
    XMStoreFloat3(&camera.position, world.r[3]);
    if (!valid_point(camera.position)) {
        throw std::invalid_argument("Entity transform produces an invalid camera position.");
    }
    auto const  orientation = direction_orientation(world);
    auto const  up_magnitude = XMVectorAbs(world.r[1]);
    float const up_scale = std::max({XMVectorGetX(up_magnitude), XMVectorGetY(up_magnitude), XMVectorGetZ(up_magnitude)});
    camera.reflected_y = up_scale > 0.F && XMVectorGetX(XMVector3Dot(orientation.r[1], world.r[1] / up_scale)) < 0.F;
    auto const forward = orientation.r[2];
    camera.yaw = std::atan2(XMVectorGetX(forward), XMVectorGetZ(forward));
    camera.pitch = std::asin(std::clamp(XMVectorGetY(forward), -1.F, 1.F));
    auto const right = XMVectorSet(std::cos(camera.yaw), 0, -std::sin(camera.yaw), 0);
    auto const up = XMVector3Cross(forward, right);
    auto const authored_right = orientation.r[0];
    camera.roll = std::atan2(XMVectorGetX(XMVector3Dot(authored_right, up)), XMVectorGetX(XMVector3Dot(authored_right, right)));
    return camera;
}

std::size_t require_transform(EntityTransforms const& transforms, EntityId entity) {
    auto const row = transforms.index(entity);
    if (!row) {
        throw std::invalid_argument(std::format("Scene entity {} was not found.", entity));
    }
    return *row;
}
} // namespace

Camera evaluate_scene_camera(SceneDocument const& document) { return evaluate_scene_camera(document, EntityTransforms(document)); }

Camera evaluate_scene_camera(SceneDocument const& document, EntityTransforms const& transforms) {
    auto const entity = select_runtime_camera(document);
    return entity ? evaluate_entity_camera(document, entity, transforms) : Camera{};
}

Camera evaluate_entity_camera(EntityWorld const& document, EntityId const entity) {
    EntityTransforms const transforms(document);
    return evaluate_entity_camera(document, entity, transforms);
}

Camera evaluate_entity_camera(EntityWorld const& document, EntityId const entity, EntityTransforms const& transforms,
                              CameraClipping clipping) {
    return evaluate_camera(document.get<CameraComponent>(entity), transforms.world(require_transform(transforms, entity)), clipping);
}

EntityId select_runtime_camera(SceneDocument const& document) {
    if (document.has<CameraComponent>(document.active_camera)) {
        return document.active_camera;
    }
    EntityId first = 0;
    document.each<CameraComponent>([&](EntityId entity, CameraComponent const&) {
        if (entity < first_inherited_entity_id && (!first || entity < first)) {
            first = entity;
        }
    });
    return first;
}

CameraComponent const* authored_camera(SceneDocument const& document) { return document.try_get<CameraComponent>(document.active_camera); }
LightComponent const* authored_sun(SceneDocument const& document) { return document.try_get<LightComponent>(document.active_sun); }
Environment const* authored_environment(SceneDocument const& document) {
    return document.try_get<Environment>(document.active_environment);
}

Environment const& scene_environment(SceneDocument const& document) {
    static constexpr Environment empty{};
    auto const*                  environment = authored_environment(document);
    return environment != nullptr ? *environment : empty;
}

assets::ProceduralSkyParameters const* environment_sky(Environment const& environment, assets::AssetDatabase const& database) {
    if (environment.sky_source() == EnvironmentSource::ProceduralAtmosphere) {
        return &environment.procedural_sky;
    }
    auto const* record = environment.texture ? database.find(environment.texture) : nullptr;
    auto const* texture = record ? record->get<assets::EnvironmentTextureAsset>() : nullptr;
    return texture && texture->sky ? &*texture->sky : nullptr;
}

assets::SceneAsset capture_scene(EntityWorld const& document, EntityId const root) {
    return {.graph = SceneDocument{capture_subgraph(document, root)}};
}

} // namespace tajs::scene
