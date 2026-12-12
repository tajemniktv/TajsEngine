#pragma once

#include "engine/scene/navigation.h"

#include <span>

namespace tajs::scene {
// A transient convex decomposition of a collision bake. Each horizontal
// rectangle is walkable at one height and connects only across shared edges.
struct NavigationPortal {
    std::uint32_t     neighbor;
    DirectX::XMFLOAT2 left_xz, right_xz;
};

struct NavigationPolygon {
    Bounds                        bounds;
    std::vector<NavigationPortal> portals{};
};

class NavigationMesh {
public:
    explicit NavigationMesh(NavigationSurface const& surface, std::span<Bounds const> obstacles = {});
    [[nodiscard]] std::span<NavigationPolygon const> polygons() const { return polygons_; }
    [[nodiscard]] std::size_t blocked_samples() const { return blocked_samples_; }
    // Box column visits before polygon reconstruction, including overlaps between obstacles.
    [[nodiscard]] std::size_t obstacle_column_visits() const { return obstacle_column_visits_; }
    // Project the endpoints onto nearby floors. Returns an empty route when
    // either endpoint is obstructed, outside the bake, or unreachable.
    [[nodiscard]] std::vector<DirectX::XMFLOAT3> path(DirectX::XMFLOAT3 start, DirectX::XMFLOAT3 goal) const;

private:
    std::vector<NavigationPolygon> polygons_;
    std::size_t                    blocked_samples_ = 0;
    std::size_t                    obstacle_column_visits_ = 0;
    float                          projection_limit_ = 0;
};
} // namespace tajs::scene
