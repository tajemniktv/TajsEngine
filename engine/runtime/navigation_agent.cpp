#include "engine/runtime/navigation_agent.h"

#include <cmath>
#include <stdexcept>

namespace tajs::runtime {
bool NavigationAgent::plan(scene::NavigationMesh const& mesh, DirectX::XMFLOAT3 goal) {
    route_ = mesh.path(position_, goal);
    segment_distance_m_ = 0;
    next_ = 0;
    if (route_.empty()) {
        return false;
    }
    position_ = route_.front();
    next_ = 1;
    return true;
}

void NavigationAgent::advance(std::chrono::nanoseconds elapsed, float speed_m_per_s) {
    if (elapsed.count() < 0 || !std::isfinite(speed_m_per_s) || speed_m_per_s < 0) {
        throw std::invalid_argument("Agent movement requires nonnegative time and finite nonnegative speed.");
    }
    if (next_ == route_.size()) {
        return;
    }
    segment_distance_m_ += std::chrono::duration<double>(elapsed).count() * speed_m_per_s;
    while (next_ < route_.size()) {
        auto const&  a = route_[next_ - 1];
        auto const&  b = route_[next_];
        double const length = std::hypot(static_cast<double>(b.x) - a.x, static_cast<double>(b.y) - a.y, static_cast<double>(b.z) - a.z);
        if (segment_distance_m_ < length) {
            auto const t = static_cast<float>(segment_distance_m_ / length);
            position_ = {std::lerp(a.x, b.x, t), std::lerp(a.y, b.y, t), std::lerp(a.z, b.z, t)};
            return;
        }
        position_ = b;
        segment_distance_m_ -= length;
        ++next_;
    }
}
} // namespace tajs::runtime
