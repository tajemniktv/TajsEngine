#pragma once
#include "engine/scene/navigation_mesh.h"

class dtNavMesh;
namespace tajs::scene {
class RecastNavigation {
public:
    RecastNavigation(NavigationSurface const& surface, std::span<std::uint32_t const> owners, std::uint32_t blocked,
                     NavigationTileUpdate const& update);
    NavigationTileStats stats() const { return stats_; }
    std::vector<std::array<DirectX::XMFLOAT3, 2>> edges(std::size_t limit) const;
    std::vector<DirectX::XMFLOAT3> path(DirectX::XMFLOAT3 start, DirectX::XMFLOAT3 goal) const;

private:
    struct Tile;
    std::vector<std::shared_ptr<Tile const>> tiles_;
    std::shared_ptr<dtNavMesh>               mesh_;
    NavigationTileStats                      stats_;
    Bounds                                   bounds_;
    std::array<float, 10>                    configuration_;
    float                                    limit_;
    int                                      nodes_{};
};
}
