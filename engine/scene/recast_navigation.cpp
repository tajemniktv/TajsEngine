#include "engine/scene/recast_navigation.h"
#include <recastnavigation/Recast/Include/Recast.h>
#include <recastnavigation/Detour/Include/DetourAlloc.h>
#include <recastnavigation/Detour/Include/DetourNavMesh.h>
#include <recastnavigation/Detour/Include/DetourNavMeshBuilder.h>
#include <recastnavigation/Detour/Include/DetourNavMeshQuery.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
namespace tajs::scene {
namespace {
void require_build(bool success) {
    if (!success)
        throw std::runtime_error("Recast navigation tile construction failed");
}
}
RecastNavigation::RecastNavigation(NavigationSettings const& settings, unsigned columns, unsigned rows, std::span<RecastFloor const> floors)
    : bounds_(settings.bounds), limit_(std::max(settings.cell_m, settings.step_m)) {
    if (floors.empty())
        return;
    // Collision, clearance, radius and obstacle carving are already resolved.
    // Keep a thin span below each floor, preserving stacked walkable layers.
    auto const& [lo, hi] = bounds_;
    float const   ch = std::max(.01F, (hi.y - lo.y) / (RC_SPAN_MAX_HEIGHT - 3));
    float const   origin[] = {lo.x, lo.y - ch, lo.z}, end[] = {hi.x, hi.y + ch, hi.z};
    int const     clearance = static_cast<int>(std::ceil(settings.agent_height_m / ch));
    int const     climb = static_cast<int>(std::floor(settings.step_m / ch));
    rcContext     ctx(false);
    rcHeightfield field;
    require_build(rcCreateHeightfield(&ctx, field, static_cast<int>(columns), static_cast<int>(rows), origin, end, settings.cell_m, ch));
    for (auto [column, height] : floors) {
        auto top = std::lround((height - origin[1]) / ch);
        require_build(top >= 1 && top <= RC_SPAN_MAX_HEIGHT);
        require_build(rcAddSpan(&ctx, field, static_cast<int>(column % columns), static_cast<int>(column / columns),
                                static_cast<unsigned short>(top - 1), static_cast<unsigned short>(top), RC_WALKABLE_AREA, 0));
    }
    rcCompactHeightfield compact;
    require_build(rcBuildCompactHeightfield(&ctx, clearance, climb, field, compact));
    require_build(rcBuildRegionsMonotone(&ctx, compact, 0, 0, 0));
    rcContourSet contours;
    require_build(rcBuildContours(&ctx, compact, .1F, 0, contours));
    if (!contours.nconts)
        return;
    rcPolyMesh poly;
    require_build(rcBuildPolyMesh(&ctx, contours, DT_VERTS_PER_POLYGON, poly));
    if (!poly.npolys)
        return;
    require_build(poly.npolys < 32768);
    std::fill_n(poly.flags, poly.npolys, 1);
    dtNavMeshCreateParams params{};
    params.verts = poly.verts;
    params.vertCount = poly.nverts;
    params.polys = poly.polys;
    params.polyAreas = poly.areas;
    params.polyFlags = poly.flags;
    params.polyCount = poly.npolys;
    params.nvp = poly.nvp;
    params.walkableHeight = settings.agent_height_m;
    params.walkableClimb = settings.step_m;
    params.walkableRadius = settings.agent_radius_m;
    std::copy_n(poly.bmin, 3, params.bmin);
    std::copy_n(poly.bmax, 3, params.bmax);
    params.cs = poly.cs;
    params.ch = poly.ch;
    params.buildBvTree = true;
    mesh_.reset(dtAllocNavMesh(), dtFreeNavMesh);
    require_build(mesh_ != nullptr);
    unsigned char* data = nullptr;
    int            size = 0;
    require_build(dtCreateNavMeshData(&params, &data, &size));
    if (dtStatusFailed(mesh_->init(data, size, DT_TILE_FREE_DATA))) {
        dtFree(data);
        require_build(false);
    }
    nodes_ = std::max(16, poly.npolys);
}
std::vector<std::array<DirectX::XMFLOAT3, 2>> RecastNavigation::edges(std::size_t limit) const {
    std::vector<std::array<DirectX::XMFLOAT3, 2>> result;
    if (!mesh_)
        return result;
    dtNavMesh const& nav = *mesh_;
    auto const&      tile = *nav.getTile(0);
    auto             vertex = [&](unsigned index) {
        auto point = tile.verts + 3 * index;
        return DirectX::XMFLOAT3{point[0], point[1], point[2]};
    };
    for (int i = 0; i < tile.header->polyCount && result.size() < limit; ++i) {
        auto const& poly = tile.polys[i];
        for (int j = 0; j < poly.vertCount && result.size() < limit; ++j) {
            // Internal neighbours are one-based. Draw each shared boundary once.
            if (poly.neis[j] && poly.neis[j] <= i)
                continue;
            result.push_back({vertex(poly.verts[j]), vertex(poly.verts[(j + 1) % poly.vertCount])});
        }
    }
    return result;
}

std::vector<DirectX::XMFLOAT3> RecastNavigation::path(DirectX::XMFLOAT3 start, DirectX::XMFLOAT3 goal) const {
    if (!mesh_)
        return {};
    dtNavMeshQuery query;
    require_build(dtStatusSucceed(query.init(mesh_.get(), nodes_)));
    dtQueryFilter filter;
    auto          project = [&](DirectX::XMFLOAT3 p, dtPolyRef& ref, float* result) {
        if (!(p.x >= bounds_.min.x && p.x <= bounds_.max.x && p.z >= bounds_.min.z && p.z <= bounds_.max.z && std::isfinite(p.y)))
            return false;
        float const pos[] = {p.x, p.y, p.z}, extent[] = {.0001F, limit_, .0001F};
        return dtStatusSucceed(query.findNearestPoly(pos, extent, &filter, &ref, result)) && ref &&
               std::abs(result[0] - p.x) <= extent[0] && std::abs(result[2] - p.z) <= extent[2] && std::abs(result[1] - p.y) <= limit_;
    };
    dtPolyRef first{}, last{};
    float     a[3], b[3];
    if (!project(start, first, a) || !project(goal, last, b))
        return {};
    std::vector<dtPolyRef> corridor(nodes_);
    int                    count = 0;
    auto                   status = query.findPath(first, last, a, b, &filter, corridor.data(), &count, nodes_);
    if (dtStatusFailed(status) || !count || corridor[count - 1] != last ||
        dtStatusDetail(status, DT_PARTIAL_RESULT | DT_OUT_OF_NODES | DT_BUFFER_TOO_SMALL))
        return {};
    std::vector<float> points((count + 2) * 3);
    int                length = 0;
    status = query.findStraightPath(a, b, corridor.data(), count, points.data(), nullptr, nullptr, &length, count + 2,
                                    DT_STRAIGHTPATH_ALL_CROSSINGS);
    if (dtStatusFailed(status) || dtStatusDetail(status, DT_PARTIAL_RESULT | DT_BUFFER_TOO_SMALL))
        return {};
    std::vector<DirectX::XMFLOAT3> result;
    for (int i = 0; i < length; ++i)
        result.emplace_back(points[i * 3], points[i * 3 + 1], points[i * 3 + 2]);
    return result;
}
}
