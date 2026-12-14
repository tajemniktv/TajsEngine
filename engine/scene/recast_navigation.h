#pragma once
#include "engine/scene/navigation.h"
#include <array>
#include <memory>
#include <span>
class dtNavMesh;
namespace tajs::scene {
struct RecastFloor {
    unsigned column;
    float    height;
};
class RecastNavigation {
public:
    RecastNavigation(NavigationSettings const& settings, unsigned columns, unsigned rows, std::span<RecastFloor const> floors);
    std::vector<std::array<DirectX::XMFLOAT3, 2>> edges(std::size_t limit) const;
    std::vector<DirectX::XMFLOAT3> path(DirectX::XMFLOAT3 start, DirectX::XMFLOAT3 goal) const;

private:
    std::shared_ptr<dtNavMesh> mesh_;
    Bounds                     bounds_;
    float                      limit_;
    int                        nodes_{};
};
}
