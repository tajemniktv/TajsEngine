#include "engine/scene/navigation_mesh.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <queue>
#include <stdexcept>
#include <unordered_set>

namespace tajs::scene {
namespace {
using namespace DirectX;

constexpr auto  missing = std::numeric_limits<std::uint32_t>::max();
constexpr auto  blocked = missing - 1U;
constexpr float floor_tolerance = .0001F;

bool finite(XMFLOAT3 const& value) { return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z); }

bool overlaps(Bounds const& floor, Bounds const& obstacle, NavigationSettings const& settings) {
    auto const radius = settings.agent_radius_m;
    return floor.max.x > obstacle.min.x - radius && floor.min.x < obstacle.max.x + radius && floor.max.z > obstacle.min.z - radius &&
           floor.min.z < obstacle.max.z + radius && floor.min.y + settings.agent_height_m > obstacle.min.y &&
           floor.min.y + floor_tolerance < obstacle.max.y;
}
} // namespace

NavigationMesh::NavigationMesh(NavigationSurface const& surface, std::span<Bounds const> obstacles) {
    auto const& settings = surface.settings_;
    projection_limit_ = std::max(settings.cell_m, settings.step_m);
    auto const& samples = surface.samples_;
    auto const& offsets = surface.column_starts_;
    auto const  columns = surface.columns_, rows = surface.rows_;
    if (obstacles.size() > 4096U || (!obstacles.empty() && samples.size() > 8'000'000U / obstacles.size())) {
        throw std::invalid_argument("Too many dynamic navigation obstacles for the bake size.");
    }
    for (auto const& [low, high] : obstacles) {
        if (!finite(low) || !finite(high) || low.x >= high.x || low.y >= high.y || low.z >= high.z) {
            throw std::invalid_argument("Dynamic navigation obstacles require finite increasing bounds.");
        }
    }
    auto const boundary = [&](unsigned index, float low, float high) {
        return std::min(high, static_cast<float>(low + static_cast<double>(index) * settings.cell_m));
    };
    auto const point = [&](unsigned x, unsigned z, float y) {
        auto const& [low, high] = settings.bounds;
        return XMFLOAT3{boundary(x, low.x, high.x), y, boundary(z, low.z, high.z)};
    };
    std::vector<std::uint32_t> owners(samples.size(), missing);
    if (!obstacles.empty()) {
        for (std::uint32_t i = 0; i < samples.size(); ++i) {
            auto const [column, y] = samples[i];
            auto const   x = column % columns, z = column / columns;
            Bounds const floor{point(x, z, y), point(x + 1U, z + 1U, y)};
            if (std::ranges::any_of(obstacles, [&](Bounds const& obstacle) { return overlaps(floor, obstacle, settings); })) {
                owners[i] = blocked;
                ++blocked_samples_;
            }
        }
    }

    // Merge consecutive equal-height runs. Keep stepped and stacked floors
    // separate, even when both layers fit within one grid column.
    auto const available = [&](unsigned x, unsigned z, float height) {
        auto const column = z * columns + x;
        for (auto j = offsets[column]; j < offsets[column + 1U]; ++j) {
            if (owners[j] == missing && samples[j].height == height) {
                return j;
            }
        }
        return missing;
    };
    std::vector<std::uint32_t> run;
    for (std::uint32_t i = 0; i < samples.size(); ++i) {
        if (owners[i] != missing) {
            continue;
        }
        auto const [column, y] = samples[i];
        auto const left = column % columns, front = column / columns;
        auto const polygon = static_cast<std::uint32_t>(polygons_.size());
        auto       right = left;
        while (right < columns && available(right, front, y) != missing) {
            ++right;
        }
        auto back = front;
        for (; back < rows; ++back) {
            run.clear();
            for (auto x = left; x < right; ++x) {
                auto const id = available(x, back, y);
                if (id == missing) {
                    break;
                }
                run.push_back(id);
            }
            if (run.size() != right - left) {
                break;
            }
            for (auto id : run) {
                owners[id] = polygon;
            }
        }
        polygons_.push_back({.bounds = {point(left, front, y), point(right, back, y)}});
    }

    // Adjacent samples prove connectivity. A pair of rectangles can share
    // only one continuous edge, so record the full span once in each direction.
    std::unordered_set<std::uint64_t> linked;
    auto const                        connect = [&](std::uint32_t a, unsigned column) {
        auto& first = polygons_[a];
        for (auto j = offsets[column]; j < offsets[column + 1U]; ++j) {
            auto const b = owners[j];
            if (a == b || b == blocked || std::abs(first.bounds.min.y - samples[j].height) > settings.step_m + floor_tolerance) {
                continue;
            }
            auto const key = (static_cast<std::uint64_t>(std::min(a, b)) << 32U) | std::max(a, b);
            if (!linked.insert(key).second) {
                continue;
            }
            auto&          second = polygons_[b];
            auto const&    p = first.bounds;
            auto const&    q = second.bounds;
            XMFLOAT2 const left{std::max(p.min.x, q.min.x), std::max(p.min.z, q.min.z)};
            XMFLOAT2 const right{std::min(p.max.x, q.max.x), std::min(p.max.z, q.max.z)};
            if ((left.x == right.x && left.y < right.y) || (left.y == right.y && left.x < right.x)) {
                first.portals.push_back({b, left, right});
                second.portals.push_back({a, right, left});
            }
        }
    };
    for (std::uint32_t i = 0; i < samples.size(); ++i) {
        if (owners[i] == blocked) {
            continue;
        }
        auto const column = samples[i].column;
        if (column % columns + 1U < columns) {
            connect(owners[i], column + 1U);
        }
        if (column / columns + 1U < rows) {
            connect(owners[i], column + columns);
        }
    }
}

std::vector<XMFLOAT3> NavigationMesh::path(XMFLOAT3 start, XMFLOAT3 goal) const {
    auto const project = [&](XMFLOAT3& position) {
        auto  best = missing;
        float distance = projection_limit_;
        for (std::uint32_t i = 0; i < polygons_.size(); ++i) {
            auto const& [low, high] = polygons_[i].bounds;
            if (position.x >= low.x && position.x <= high.x && position.z >= low.z && position.z <= high.z &&
                std::abs(position.y - low.y) <= distance) {
                best = i;
                distance = std::abs(position.y - low.y);
            }
        }
        if (best != missing) {
            position.y = polygons_[best].bounds.min.y;
        }
        return best;
    };
    auto const first = project(start), last = project(goal);
    if (first == missing || last == missing) {
        return {};
    }
    std::vector<std::uint32_t> parents(polygons_.size(), missing);
    std::vector<XMFLOAT2>      crossings(polygons_.size());
    std::queue<std::uint32_t>  pending;
    pending.push(first);
    parents[first] = first;
    while (!pending.empty() && parents[last] == missing) {
        auto const current = pending.front();
        pending.pop();
        for (auto const& [next, left, right] : polygons_[current].portals) {
            if (parents[next] == missing) {
                parents[next] = current;
                crossings[next] = {std::midpoint(left.x, right.x), std::midpoint(left.y, right.y)};
                pending.push(next);
            }
        }
    }
    if (parents[last] == missing) {
        return {};
    }
    // Every horizontal segment lies inside one convex polygon. Preserve
    // both heights at a ledge so the follower cannot cut through a step.
    std::vector<XMFLOAT3> route{goal};
    auto const            append = [&](XMFLOAT3 point) {
        auto const& previous = route.back();
        if (point.x != previous.x || point.y != previous.y || point.z != previous.z) {
            route.push_back(point);
        }
    };
    for (auto i = last; i != first; i = parents[i]) {
        auto const crossing = crossings[i];
        append({crossing.x, polygons_[i].bounds.min.y, crossing.y});
        append({crossing.x, polygons_[parents[i]].bounds.min.y, crossing.y});
    }
    append(start);
    std::ranges::reverse(route);
    return route;
}
} // namespace tajs::scene
