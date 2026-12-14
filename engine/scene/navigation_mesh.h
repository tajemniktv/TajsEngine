#pragma once

#include "engine/scene/navigation.h"

#include <array>
#include <span>
#include <memory>
#include <optional>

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

enum class NavigationBackend { Native, RecastPrototype };
class RecastNavigation;
class NavigationMesh;
struct NavigationTileUpdate {
    // Reuse unchanged tiles from an immutable prior snapshot. Only the XZ
    // extent selects resident tiles; stacked floors always stream together.
    NavigationMesh const* previous = nullptr;
    std::optional<Bounds> resident{};
    std::stop_token       stop{};
};
struct NavigationTileStats {
    std::size_t resident{}, rebuilt{}, reused{}, polygons{};
    // Payload sizes, excluding allocator and container overhead. Cached tile
    // input and encoded bytes may be shared across successive snapshots.
    std::size_t detour_bytes{}, cache_bytes{};
};
class NavigationMesh {
public:
    explicit NavigationMesh(NavigationSurface const& surface, std::span<Bounds const> obstacles = {},
                            NavigationBackend backend = NavigationBackend::Native, NavigationTileUpdate update = {});
    [[nodiscard]] NavigationTileStats tile_stats() const;
    [[nodiscard]] std::vector<std::array<DirectX::XMFLOAT3, 2>> recast_edges(std::size_t limit) const;
    [[nodiscard]] std::span<NavigationPolygon const> polygons() const { return polygons_; }
    [[nodiscard]] std::size_t blocked_samples() const { return blocked_samples_; }
    // Box column visits before polygon reconstruction, including overlaps between obstacles.
    [[nodiscard]] std::size_t obstacle_column_visits() const { return obstacle_column_visits_; }
    // Project the endpoints onto nearby floors. Returns an empty route when
    // either endpoint is obstructed, outside the bake, or unreachable.
    [[nodiscard]] std::vector<DirectX::XMFLOAT3> path(DirectX::XMFLOAT3 start, DirectX::XMFLOAT3 goal) const;

private:
    friend class RecastNavigation;
    std::shared_ptr<RecastNavigation const> recast_;
    std::vector<NavigationPolygon>          polygons_;
    std::size_t                             blocked_samples_ = 0;
    std::size_t                             obstacle_column_visits_ = 0;
    float                                   projection_limit_ = 0;
};
} // namespace tajs::scene
