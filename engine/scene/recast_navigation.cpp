#include "engine/scene/recast_navigation.h"
#include <recastnavigation/Recast/Include/Recast.h>
#include <recastnavigation/Detour/Include/DetourAlloc.h>
#include <recastnavigation/Detour/Include/DetourNavMesh.h>
#include <recastnavigation/Detour/Include/DetourNavMeshBuilder.h>
#include <recastnavigation/Detour/Include/DetourNavMeshQuery.h>
#include "engine/core/tasks.h"
#include <atomic>
#include <cstring>
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
namespace tajs::scene {
namespace {
void require_build(bool success) {
    if (!success) {
        throw std::runtime_error("Recast navigation tile construction failed");
    }
}
constexpr unsigned tile_cells = 32;
constexpr unsigned border = 1;
constexpr unsigned padded = tile_cells + 2 * border;
}

struct RecastNavigation::Tile {
    std::vector<NavigationSurface::Sample>            floors;
    std::unique_ptr<unsigned char, decltype(&dtFree)> data{nullptr, dtFree};
    int                                               bytes = 0, polygons = 0;
    void build(NavigationSettings const& settings, unsigned columns, unsigned tx, unsigned tz);
};

void RecastNavigation::Tile::build(NavigationSettings const& settings, unsigned columns, unsigned tx, unsigned tz) {
    if (floors.empty()) {
        return;
    }
    // Collision, clearance, radius and obstacle carving are already resolved.
    // Keep a thin span below each floor, preserving stacked walkable layers.
    auto const& [lo, hi] = settings.bounds;
    float const   ch = std::max(.01F, (hi.y - lo.y) / (RC_SPAN_MAX_HEIGHT - 3));
    auto const    x0 = tx * tile_cells, z0 = tz * tile_cells;
    auto const    cell = settings.cell_m;
    float const   origin[] = {lo.x + x0 * cell - cell, lo.y - ch, lo.z + z0 * cell - cell};
    float const   end[] = {origin[0] + padded * cell, hi.y + ch, origin[2] + padded * cell};
    int const     clearance = static_cast<int>(std::ceil(settings.agent_height_m / ch));
    int const     climb = static_cast<int>(std::floor(settings.step_m / ch));
    rcContext     ctx(false);
    rcHeightfield field;
    require_build(rcCreateHeightfield(&ctx, field, padded, padded, origin, end, settings.cell_m, ch));
    for (auto [column, height] : floors) {
        auto top = std::lround((height - origin[1]) / ch);
        require_build(top >= 1 && top <= RC_SPAN_MAX_HEIGHT);
        require_build(rcAddSpan(&ctx, field, static_cast<int>(column % columns + border - x0),
                                static_cast<int>(column / columns + border - z0), static_cast<unsigned short>(top - 1),
                                static_cast<unsigned short>(top), RC_WALKABLE_AREA, 0));
    }
    rcCompactHeightfield compact;
    require_build(rcBuildCompactHeightfield(&ctx, clearance, climb, field, compact));
    // Watershed avoids the monotone sweep's width-sized scratch array,
    // which is insufficient for heavily layered, fragmented rows.
    require_build(compact.spanCount < RC_BORDER_REG - 4);
    require_build(rcBuildDistanceField(&ctx, compact));
    require_build(rcBuildRegions(&ctx, compact, border, 0, 0));
    rcContourSet contours;
    require_build(rcBuildContours(&ctx, compact, .1F, 0, contours));
    if (!contours.nconts) {
        return;
    }
    rcPolyMesh poly;
    require_build(rcBuildPolyMesh(&ctx, contours, DT_VERTS_PER_POLYGON, poly));
    if (!poly.npolys) {
        return;
    }
    require_build(poly.npolys < 32768);
    std::fill_n(poly.flags, poly.npolys, 1);
    dtNavMeshCreateParams params{};
    params.tileX = static_cast<int>(tx);
    params.tileY = static_cast<int>(tz);
    params.verts = poly.verts;
    params.vertCount = poly.nverts;
    params.polys = poly.polys;
    params.polyAreas = poly.areas;
    params.polyFlags = poly.flags;
    params.polyCount = poly.npolys;
    params.nvp = poly.nvp;
    params.walkableHeight = settings.agent_height_m;
    // Detour overlapSlabs allows twice this value across an external link.
    params.walkableClimb = .5F * (settings.step_m + .0001F);
    params.walkableRadius = settings.agent_radius_m;
    std::copy_n(poly.bmin, 3, params.bmin);
    std::copy_n(poly.bmax, 3, params.bmax);
    params.cs = poly.cs;
    params.ch = poly.ch;
    params.buildBvTree = true;
    unsigned char* raw = nullptr;
    require_build(dtCreateNavMeshData(&params, &raw, &bytes));
    data.reset(raw);
    polygons = poly.npolys;
}

RecastNavigation::RecastNavigation(NavigationSurface const& surface, std::span<std::uint32_t const> owners, std::uint32_t blocked,
                                   NavigationTileUpdate const& update)
    : bounds_(surface.settings_.bounds), limit_(std::max(surface.settings_.cell_m, surface.settings_.step_m)) {
    auto const& settings = surface.settings_;
    auto const& [lo, hi] = bounds_;
    auto const columns = surface.columns_, rows = surface.rows_;
    auto const nx = (columns + tile_cells - 1) / tile_cells, nz = (rows + tile_cells - 1) / tile_cells;
    configuration_ = {lo.x,           lo.y, lo.z, hi.x, hi.y, hi.z, settings.cell_m, settings.agent_height_m, settings.agent_radius_m,
                      settings.step_m};
    auto const* old = update.previous ? update.previous->recast_.get() : nullptr;
    if (old && old->configuration_ != configuration_) {
        old = nullptr;
    }
    auto const region = update.resident.value_or(bounds_);
    if (!(region.min.x < region.max.x && region.min.z < region.max.z && std::isfinite(region.min.x) && std::isfinite(region.min.z) &&
          std::isfinite(region.max.x) && std::isfinite(region.max.z))) {
        throw std::invalid_argument("Streaming requires finite increasing navigation bounds.");
    }
    auto check_stop = [&] {
        if (update.stop.stop_requested()) {
            throw std::runtime_error("Navigation tile update cancelled.");
        }
    };
    float const side = tile_cells * settings.cell_m;
    tiles_.resize(nx * nz);
    std::vector<unsigned> selected;
    for (unsigned tz = 0; tz < nz; ++tz) {
        for (unsigned tx = 0; tx < nx; ++tx) {
            if (lo.x + tx * side < region.max.x && std::min(hi.x, lo.x + (tx + 1) * side) > region.min.x &&
                lo.z + tz * side < region.max.z && std::min(hi.z, lo.z + (tz + 1) * side) > region.min.z) {
                selected.push_back(tz * nx + tx);
            }
        }
    }
    check_stop();
    stats_.resident = selected.size();
    if (selected.empty()) {
        return;
    }
    std::atomic_size_t next{};
    core::parallel_invoke(static_cast<unsigned>(std::min<std::size_t>(4, selected.size())), [&] {
        std::vector<NavigationSurface::Sample> floors;
        for (;;) {
            check_stop();
            auto const slot = next++;
            if (slot >= selected.size()) {
                return;
            }
            auto const index = selected[slot], tx = index % nx, tz = index / nx;
            auto const left = tx ? tx * tile_cells - border : 0U;
            auto const right = std::min(columns, (tx + 1) * tile_cells + border);
            auto const front = tz ? tz * tile_cells - border : 0U;
            auto const back = std::min(rows, (tz + 1) * tile_cells + border);
            floors.clear();
            floors.reserve((right - left) * (back - front));
            // Include the adjacent column in the cache key so a change at
            // a portal invalidates both sides, even across a streaming edge.
            for (auto z = front; z < back; ++z) {
                auto const start = surface.column_starts_[z * columns + left];
                auto const end = surface.column_starts_[z * columns + right];
                if (owners.empty()) {
                    floors.insert(floors.end(), surface.samples_.begin() + start, surface.samples_.begin() + end);
                } else {
                    for (auto i = start; i < end; ++i) {
                        if (owners[i] != blocked) {
                            floors.push_back(surface.samples_[i]);
                        }
                    }
                }
            }
            if (old && old->tiles_[index] && old->tiles_[index]->floors == floors) {
                tiles_[index] = old->tiles_[index];
            } else {
                auto tile = std::make_shared<Tile>();
                if (!floors.empty()) {
                    tile->floors = std::move(floors);
                }
                tile->build(settings, columns, tx, tz);
                tiles_[index] = std::move(tile);
            }
        }
    });
    // Detour mutates the link table in each tile. Give every published
    // snapshot private copies, relink in stable order, and leave all prior
    // query readers untouched on cancellation or failure.
    dtNavMeshParams params{};
    params.orig[0] = lo.x;
    params.orig[1] = lo.y;
    params.orig[2] = lo.z;
    params.tileWidth = params.tileHeight = side;
    params.maxTiles = static_cast<int>(selected.size());
    params.maxPolys = 32768;
    mesh_.reset(dtAllocNavMesh(), dtFreeNavMesh);
    require_build(mesh_ && dtStatusSucceed(mesh_->init(&params)));
    for (auto index : selected) {
        check_stop();
        auto const& tile = *tiles_[index];
        stats_.reused += old && old->tiles_[index] == tiles_[index];
        stats_.cache_bytes += tile.floors.capacity() * sizeof(NavigationSurface::Sample) + tile.bytes;
        if (!tile.bytes) {
            continue;
        }
        auto* copy = static_cast<unsigned char*>(dtAlloc(tile.bytes, DT_ALLOC_PERM));
        require_build(copy != nullptr);
        std::memcpy(copy, tile.data.get(), tile.bytes);
        if (dtStatusFailed(mesh_->addTile(copy, tile.bytes, DT_TILE_FREE_DATA, 0, nullptr))) {
            dtFree(copy);
            require_build(false);
        }
        stats_.detour_bytes += tile.bytes;
        stats_.polygons += tile.polygons;
    }
    stats_.rebuilt = stats_.resident - stats_.reused;
    nodes_ = static_cast<int>(std::clamp<std::size_t>(stats_.polygons * 4, 16, 65535));
}

std::vector<std::array<DirectX::XMFLOAT3, 2>> RecastNavigation::edges(std::size_t limit) const {
    std::vector<std::array<DirectX::XMFLOAT3, 2>> result;
    if (!mesh_)
        return result;
    dtNavMesh const& nav = *mesh_;
    for (int t = 0; t < nav.getMaxTiles() && result.size() < limit; ++t) {
        auto const& tile = *nav.getTile(t);
        if (!tile.header) {
            continue;
        }
        auto vertex = [&](unsigned index) {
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
