#include "engine/scene/cloth.h"

#include "engine/scene/effect_visibility.h"
#include "engine/scene/render_world.h"

#include <cmath>
#include <stdexcept>

namespace tajs::scene {
namespace {
using namespace DirectX;

constexpr XMFLOAT2 uv(unsigned i) {
    constexpr float step = 1.F / (cloth_side - 1);
    return {static_cast<float>(i % cloth_side) * step, static_cast<float>(i / cloth_side) * step};
}
} // namespace

std::vector<ClothPose> rest_cloth_panels(EntityWorld const& document, EntityTransforms const& transforms) {
    std::vector<ClothPose> panels;
    if (!document.registry().count<ClothPanelComponent>()) {
        return panels;
    }
    // Admission follows document order, independent of sparse pool removals.
    for (auto entity : document.entities()) {
        auto const* panel = document.try_get<ClothPanelComponent>(entity);
        if (!panel || !can_simulate_effect(document, entity)) {
            continue;
        }
        validate_cloth_panel(*panel);
        auto const matrix = transforms.world(transforms.index(entity).value());
        auto const right = matrix.r[0] * panel->width_m;
        auto const up = matrix.r[1] * panel->height_m;
        auto const normal = XMVector3Normalize(XMVector3Cross(right, up));
        auto&      pose = panels.emplace_back();
        pose.entity = entity;
        XMStoreFloat3(&pose.origin, matrix.r[3]);
        XMStoreFloat3(&pose.wind_mps2, normal * panel->wind_mps2);
        for (unsigned i = 0; i < cloth_vertices; ++i) {
            auto const st = uv(i);
            XMStoreFloat3(&pose.offsets[i], right * (st.x - .5F) + up * (.5F - st.y));
        }
        if (panels.size() == cloth_panel_limit) {
            break;
        }
    }
    return panels;
}

EvaluatedStaticMeshSection cloth_section(ClothPose const& pose) {
    auto mesh = std::make_shared<assets::MeshAsset>();
    mesh->vertices.reserve(cloth_vertices);
    mesh->indices.assign(cloth_indices.begin(), cloth_indices.end());
    mesh->deformation_active = true;
    mesh->texcoord_mask = 1;
    if (auto previous = pose.previous_mesh.lock(); previous && previous->vertices.size() == cloth_vertices) {
        mesh->previous_pose_source = previous;
        mesh->previous_pose_valid = true;
        mesh->previous_positions.reserve(cloth_vertices);
        for (auto const& vertex : previous->vertices) {
            mesh->previous_positions.push_back(vertex.position);
        }
    }
    auto const point = [&](unsigned i) { return XMLoadFloat3(&pose.offsets[i]); };
    auto       minimum = point(0);
    auto       maximum = minimum;
    for (unsigned i = 0; i < cloth_vertices; ++i) {
        auto const p = point(i);
        if (XMVector3IsNaN(p) || XMVector3IsInfinite(p)) {
            throw std::runtime_error("Nonfinite cloth position.");
        }
        minimum = XMVectorMin(minimum, p);
        maximum = XMVectorMax(maximum, p);
        auto const right = point(i % cloth_side + 1 < cloth_side ? i + 1 : i) - point(i % cloth_side ? i - 1 : i);
        auto const up = point(i >= cloth_side ? i - cloth_side : i) - point(i + cloth_side < cloth_vertices ? i + cloth_side : i);
        auto const cross = XMVector3Cross(right, up);
        XMFLOAT3   normal{0, 0, 1};
        if (XMVectorGetX(XMVector3LengthSq(cross)) > 1.e-16F) {
            XMStoreFloat3(&normal, XMVector3Normalize(cross));
        }
        mesh->vertices.push_back({.position = pose.offsets[i], .normal = normal, .uv = uv(i)});
    }
    XMStoreFloat3(&mesh->min, minimum);
    XMStoreFloat3(&mesh->max, maximum);
    auto const translation = XMMatrixTranslationFromVector(XMLoadFloat3(&pose.origin));
    XMFLOAT4X4 transform;
    XMStoreFloat4x4(&transform, translation);
    assets::SurfaceMaterial material;
    material.base_color = {.09F, .32F, .61F};
    material.roughness = .86F;
    return {.mesh = mesh,
            .transform = transform,
            .material = material,
            .bounds = mesh_bounds(*mesh, translation),
            .id = pose.entity,
            .primitive = cloth_primitive,
            .authored_outward_normals = true};
}
} // namespace tajs::scene
