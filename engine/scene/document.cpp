#include "engine/scene/document.h"
#include "engine/scene/components.h"
#include "engine/assets/mesh_asset.h"

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <format>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <unordered_set>

namespace tajs::scene {
namespace {
using namespace DirectX;

std::wstring normalized_extension(std::filesystem::path const& path) {
    auto extension = path.extension().wstring();
    std::ranges::transform(extension, extension.begin(),
                           [](wchar_t const character) { return static_cast<wchar_t>(std::towlower(character)); });
    return extension;
}

Bounds bounds_from_center(XMVECTOR center, XMVECTOR extents) {
    Bounds bounds{};
    XMStoreFloat3(&bounds.min, center - extents);
    XMStoreFloat3(&bounds.max, center + extents);
    return bounds;
}
} // namespace

bool is_gltf(std::filesystem::path const& path) {
    auto const extension = normalized_extension(path);
    return extension == L".gltf" || extension == L".glb";
}

LevelDocument create_default_level() {
    auto document = create_default_level(Camera{});
    document.patch<CameraComponent>(document.active_camera, [](CameraComponent& camera) { camera.inherit_clipping = true; });
    return document;
}

LevelDocument create_default_level(Camera camera) {
    LevelDocument document;
    EntityRecord  camera_entity;
    camera_entity.id = allocate_entity_id(document);
    camera_entity.name = "Camera";
    camera_entity.position = camera.position;
    auto camera_basis = XMMatrixInverse(nullptr, camera.view());
    if (camera.reflected_y) {
        camera_basis.r[1] = -camera_basis.r[1];
    }
    camera_basis.r[3] = XMVectorSet(0, 0, 0, 1);
    XMStoreFloat4x4(&camera_entity.local_basis, camera_basis);
    camera_entity.components.camera = CameraComponent{camera.near_distance_m,
                                                      camera.far_distance_m,
                                                      camera.vertical_fov_degrees,
                                                      camera.projection_kind,
                                                      camera.aspect_ratio,
                                                      camera.orthographic_width_m,
                                                      camera.orthographic_height_m,
                                                      camera.medium_absorption,
                                                      camera.medium_scattering,
                                                      camera.medium_anisotropy,
                                                      false,
                                                      camera.aperture_f_number};
    document.active_camera = camera_entity.id;
    document.insert(std::move(camera_entity));

    EntityRecord sun_entity;
    sun_entity.id = allocate_entity_id(document);
    sun_entity.name = "Directional Light";
    XMStoreFloat4x4(&sun_entity.local_basis, forward_rotation(XMVectorSet(0.62F, -0.95F, 0.48F, 0.0F)));
    sun_entity.components.light = LightComponent{
        .kind = LightKind::Directional, .properties = {.color = default_directional_color, .intensity = default_directional_intensity}};
    document.active_sun = sun_entity.id;
    document.insert(std::move(sun_entity));
    return document;
}

void remove_entity(LevelDocument& document, EntityId const entity) {
    remove_entity(static_cast<EntityWorld&>(document), entity);
    std::erase_if(document.foliage, [&](auto const& placement) { return !document.contains(placement.terrain); });
    if (document.active_camera == entity) {
        document.active_camera = 0U;
    }
    if (document.active_environment == entity) {
        document.active_environment = 0U;
    }
    if (document.active_sun == entity) {
        document.active_sun = 0U;
    }
}

void validate_level_foliage(LevelDocument const& document) {
    if (document.foliage.size() > maximum_level_foliage) {
        throw std::invalid_argument("The Level has too many terrain foliage instances.");
    }
    std::unordered_set<EntityId> identities;
    for (auto const& instance : document.foliage) {
        if (!instance.id || instance.id >= document.next_entity_id || document.contains(instance.id) ||
            !identities.insert(instance.id).second || !document.contains(instance.terrain) ||
            !geometry_component(document, instance.terrain) || !instance.mesh || !std::isfinite(instance.x_m) ||
            !std::isfinite(instance.z_m) || !std::isfinite(instance.yaw) || !(instance.scale >= .1F && instance.scale <= 10.F)) {
            throw std::invalid_argument("A foliage instance needs a reserved identity, placed terrain, mesh, and finite pose.");
        }
    }
}

std::vector<assets::AssetId> graph_asset_references(LevelDocument const& document) {
    auto ids = graph_asset_references(static_cast<EntityWorld const&>(document));
    for (auto const& instance : document.foliage) {
        ids.push_back(instance.mesh);
    }
    std::ranges::sort(ids);
    auto const duplicates = std::ranges::unique(ids);
    ids.erase(duplicates.begin(), duplicates.end());
    return ids;
}

EntityTransforms validate_level(LevelDocument const& document, TransformValidation const validation) {
    auto transforms = validate_graph(document, validation);
    validate_active_components(document);
    return transforms;
}

namespace {
Bounds cylinder_bounds(FXMMATRIX transform) {
    auto const center = transform.r[3] + transform.r[1] * 0.5F;
    auto const extents =
        XMVectorSqrt(transform.r[0] * transform.r[0] + transform.r[2] * transform.r[2]) + XMVectorAbs(transform.r[1]) * 0.5F;
    return bounds_from_center(center, extents);
}
} // namespace

Bounds mesh_bounds(assets::MeshAsset const& mesh, FXMMATRIX transform, bool const cylindrical_bounds) {
    if (cylindrical_bounds) {
        return cylinder_bounds(transform);
    }
    auto const minimum = XMLoadFloat3(&mesh.min);
    auto const maximum = XMLoadFloat3(&mesh.max);
    auto const center = minimum * .5F + maximum * .5F;
    auto const half = maximum * .5F - minimum * .5F;
    auto const extents = XMVectorAbs(transform.r[0]) * XMVectorGetX(half) + XMVectorAbs(transform.r[1]) * XMVectorGetY(half) +
                         XMVectorAbs(transform.r[2]) * XMVectorGetZ(half);
    return bounds_from_center(XMVector3TransformCoord(center, transform), extents);
}
} // namespace tajs::scene
