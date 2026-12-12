#pragma once

#include "engine/scene/navigation_mesh.h"

#include <chrono>

namespace tajs::runtime {
// Kinematic path follower. Plan again after replacing the obstacle overlay.
// The agent owns its route and never retains the mesh or source Scene.
class NavigationAgent {
public:
    explicit NavigationAgent(DirectX::XMFLOAT3 start) : position_(start) {}
    [[nodiscard]] bool plan(scene::NavigationMesh const& mesh, DirectX::XMFLOAT3 goal);
    void advance(std::chrono::nanoseconds elapsed, float speed_m_per_s);
    [[nodiscard]] DirectX::XMFLOAT3 position() const { return position_; }
    [[nodiscard]] bool arrived() const { return !route_.empty() && next_ == route_.size(); }

private:
    DirectX::XMFLOAT3              position_;
    std::vector<DirectX::XMFLOAT3> route_;
    std::size_t                    next_ = 0;
    double                         segment_distance_m_ = 0;
};
} // namespace tajs::runtime
