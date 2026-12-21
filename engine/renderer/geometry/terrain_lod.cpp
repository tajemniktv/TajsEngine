#include "engine/renderer/geometry/terrain_lod.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace tajs::renderer {
namespace {
double projected_error(scene::EvaluatedStaticMeshSection const& section, scene::Camera const& camera, unsigned width, unsigned height,
                       float local_error_m, bool vertical_only, float turn_radians = 0.F) {
    if (!std::isfinite(local_error_m) || local_error_m < 0) {
        throw std::invalid_argument("LOD error must be finite and nonnegative.");
    }
    if (local_error_m == 0) {
        return 0;
    }
    if (width == 0U || height == 0U) {
        return std::numeric_limits<double>::infinity();
    }
    using namespace DirectX;
    auto const view = camera.view();
    auto const world_view = XMLoadFloat4x4(&section.transform) * view;
    XMFLOAT3   displacement{};
    if (vertical_only) {
        XMStoreFloat3(&displacement, XMVector3TransformNormal(XMVectorSet(0, 1, 0, 0), world_view));
    } else {
        // A unit displacement in an arbitrary local direction projects onto
        // each view-space axis by at most that matrix column's length.
        XMFLOAT4X4 m{};
        XMStoreFloat4x4(&m, world_view);
        displacement = {std::hypot(m._11, m._21, m._31), std::hypot(m._12, m._22, m._32), std::hypot(m._13, m._23, m._33)};
    }
    if (turn_radians > 0) {
        // Rotation can move each column by at most angle * Frobenius norm.
        auto const padding = turn_radians * std::hypot(displacement.x, displacement.y, displacement.z);
        displacement.x += padding;
        displacement.y += padding;
        displacement.z += padding;
    }
    XMFLOAT4X4 projection{};
    XMStoreFloat4x4(&projection, camera.projection(static_cast<float>(width) / static_cast<float>(height)));
    double const scale_x = .5 * width * std::abs(projection._11);
    double const scale_y = .5 * height * std::abs(projection._22);
    double       dx = std::abs(displacement.x), dy = std::abs(displacement.y);
    if (camera.projection_kind == scene::CameraProjection::Orthographic) {
        // Constant W removes the perspective term, but a reduction can
        // still move a visible triangle across the near clipping plane.
        auto const forward = XMMatrixTranspose(view).r[2];
        auto const nearest = XMVectorSelect(XMLoadFloat3(&section.bounds.max), XMLoadFloat3(&section.bounds.min),
                                            XMVectorGreaterOrEqual(forward, XMVectorZero()));
        if (!(XMVectorGetX(XMVector3Dot(nearest, forward)) + XMVectorGetW(forward) > camera.near_distance_m))
            return std::numeric_limits<double>::infinity();
    } else {
        // The authored world AABB contains both triangulations. Its transformed
        // corners conservatively bound their complete camera-space extents.
        double minimum_z = std::numeric_limits<double>::infinity();
        double maximum_x = 0, maximum_y = 0;
        for (unsigned corner = 0U; corner < 8U; ++corner) {
            XMFLOAT3 position{};
            XMStoreFloat3(&position, XMVector3TransformCoord(XMVectorSet((corner & 1U) ? section.bounds.max.x : section.bounds.min.x,
                                                                         (corner & 2U) ? section.bounds.max.y : section.bounds.min.y,
                                                                         (corner & 4U) ? section.bounds.max.z : section.bounds.min.z, 1),
                                                             view));
            minimum_z = std::min(minimum_z, static_cast<double>(position.z));
            maximum_x = std::max(maximum_x, std::abs(static_cast<double>(position.x)));
            maximum_y = std::max(maximum_y, std::abs(static_cast<double>(position.y)));
        }
        if (!(minimum_z > camera.near_distance_m)) {
            return std::numeric_limits<double>::infinity();
        }
        // |(x+dx)/(z+dz) - x/z| <= |dx|/z_min + |x dz|/z_min^2.
        // Using only focal_length * error / distance would miss the depth term
        // on tilted/sheared terrain and near the sides of the image.
        double const depth = std::abs(displacement.z) / (minimum_z * minimum_z);
        dx = dx / minimum_z + maximum_x * depth;
        dy = dy / minimum_z + maximum_y * depth;
    }
    double const projected = static_cast<double>(local_error_m) * std::hypot(scale_x * dx, scale_y * dy);
    return std::isfinite(projected) ? projected : std::numeric_limits<double>::infinity();
}

} // namespace

double terrain_projected_error(scene::EvaluatedStaticMeshSection const& section, scene::Camera const& camera, unsigned width,
                               unsigned height, float local_error_m) {
    return projected_error(section, camera, width, height, local_error_m, true);
}

double mesh_projected_error(scene::EvaluatedStaticMeshSection const& section, scene::Camera const& camera, unsigned width, unsigned height,
                            float local_error_m, float turn_radians) {
    return projected_error(section, camera, width, height, local_error_m, false, turn_radians);
}

scene::Bounds turn_bounds(scene::Bounds box, scene::Camera const& camera, float turn_radians, float translation_m) {
    if (turn_radians <= 0.F && translation_m <= 0.F)
        return box;
    using namespace DirectX;
    auto const eye = XMLoadFloat3(&camera.position);
    auto const lo = XMLoadFloat3(&box.min);
    auto const hi = XMLoadFloat3(&box.max);
    auto const farthest = XMVectorMax(XMVectorAbs(lo - eye), XMVectorAbs(hi - eye));
    // Arc length bounds chord length, including at the farthest corner.
    // Rotating the eye displacement preserves its length. Adding that
    // radius covers simultaneous turns and translations on every axis.
    auto const pad = XMVector3Length(farthest) * turn_radians + XMVectorReplicate(translation_m);
    XMStoreFloat3(&box.min, lo - pad);
    XMStoreFloat3(&box.max, hi + pad);
    return box;
}

TerrainLodLayout::TerrainLodLayout(scene::RenderWorldSnapshot const& world) {
    for (std::size_t index = 0; index < world.sections.size(); ++index)
        if (world.sections[index].terrain_lods)
            rows_.push_back(index);
}

TerrainLodSelection TerrainLodLayout::select(scene::RenderWorldSnapshot const& world, scene::Camera const& camera, unsigned width,
                                             unsigned height, bool full_resolution) const {
    TerrainLodSelection result;
    result.levels.reserve(rows_.size());
    for (auto index : rows_) {
        auto const& section = world.sections.at(index);
        if (!section.terrain_lods)
            throw std::invalid_argument("Terrain layout no longer matches the source.");
        auto const& levels = section.terrain_lods->levels;
        if (levels.empty() || !levels.front().mesh) {
            throw std::invalid_argument("Terrain publication requires a full-resolution source mesh.");
        }
        unsigned chosen = 0;
        if (section.readers.camera && !full_resolution && section.terrain_lod_error_pixels > 0 && width != 0U && height != 0U) {
            for (unsigned level = 1U; level < levels.size(); ++level) {
                if (terrain_projected_error(section, camera, width, height, levels[level].maximum_error_m) <=
                    section.terrain_lod_error_pixels) {
                    chosen = level;
                }
            }
        }
        result.levels.push_back(chosen);
        ++result.status.chunks;
        result.status.coarsened_chunks += chosen != 0U;
        result.status.full_resolution_triangles += levels.front().mesh->indices.size() / 3U;
        result.status.rendered_triangles += levels[chosen].mesh->indices.size() / 3U;
    }
    return result;
}

void TerrainLodLayout::apply(scene::RenderWorldSnapshot& world, std::span<unsigned const> levels) const {
    if (levels.size() != rows_.size())
        throw std::invalid_argument("Terrain LOD selections must match the terrain layout.");
    for (std::size_t i = 0; i < rows_.size(); ++i) {
        auto& section = world.sections.at(rows_[i]);
        if (!section.terrain_lods)
            throw std::invalid_argument("Terrain layout no longer matches the source.");
        section.mesh = section.terrain_lods->levels.at(levels[i]).mesh;
    }
}
} // namespace tajs::renderer
