#include "engine/renderer/emitters/light_tree.h"

#include "engine/renderer/emitters/lights.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

namespace tajs::renderer {
namespace {
using Point = DirectX::XMFLOAT3;

bool finite(Point const& p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); }

float axis(Point const& point, unsigned dimension) {
    switch (dimension) {
        case 0U:
            return point.x;
        case 1U:
            return point.y;
        default:
            return point.z;
    }
}

Point minimum(Point const& a, Point const& b) { return {std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)}; }
Point maximum(Point const& a, Point const& b) { return {std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)}; }

struct LightBound {
    Point         minimum, maximum, center;
    std::uint32_t index;
};

std::optional<LightBound> local_bound(AnalyticLight const& light, std::uint32_t index) {
    if (light.kind == 0U || !finite(light.position) || !std::isfinite(light.range) || light.range <= 0.F) {
        return {};
    }
    // Match the source renderer's conservative world-scale margin. Double precision
    // avoids intermediate overflow; outward rounding also covers FP32 shader boundaries.
    double const    scale = std::max({1.0, static_cast<double>(light.range), std::abs(static_cast<double>(light.position.x)),
                                      std::abs(static_cast<double>(light.position.y)), std::abs(static_cast<double>(light.position.z))});
    double const    extent = static_cast<double>(light.range) + 1e-5 * scale;
    constexpr float limit = std::numeric_limits<float>::max();
    std::array<float, 3U> lo{}, hi{};
    for (unsigned dimension = 0U; dimension < 3U; ++dimension) {
        double const center = axis(light.position, dimension);
        double const lower = center - extent, upper = center + extent;
        if (lower <= -static_cast<double>(limit) || upper >= static_cast<double>(limit)) {
            return {};
        }
        lo[dimension] = static_cast<float>(lower);
        hi[dimension] = static_cast<float>(upper);
        if (static_cast<double>(lo[dimension]) > lower) {
            lo[dimension] = std::nextafter(lo[dimension], -limit);
        }
        if (static_cast<double>(hi[dimension]) < upper) {
            hi[dimension] = std::nextafter(hi[dimension], limit);
        }
    }
    return LightBound{{lo[0], lo[1], lo[2]}, {hi[0], hi[1], hi[2]}, light.position, index};
}

void append_tree(std::span<LightBound> lights, std::vector<LightTreeNode>& nodes) {
    auto const root = static_cast<std::uint32_t>(nodes.size());
    nodes.emplace_back();
    auto bounds_minimum = lights.front().minimum, bounds_maximum = lights.front().maximum;
    auto centers_minimum = lights.front().center, centers_maximum = lights.front().center;
    for (auto const& light : lights.subspan(1U)) {
        bounds_minimum = minimum(bounds_minimum, light.minimum);
        bounds_maximum = maximum(bounds_maximum, light.maximum);
        centers_minimum = minimum(centers_minimum, light.center);
        centers_maximum = maximum(centers_maximum, light.center);
    }
    bool const leaf = lights.size() == 1U;
    if (!leaf) {
        unsigned dimension = 0U;
        double   largest = -1.0;
        for (unsigned candidate = 0U; candidate < 3U; ++candidate) {
            double const extent = static_cast<double>(axis(centers_maximum, candidate)) - axis(centers_minimum, candidate);
            if (extent > largest) {
                largest = extent;
                dimension = candidate;
            }
        }
        auto const middle = lights.size() / 2U;
        std::ranges::nth_element(lights, lights.begin() + static_cast<std::ptrdiff_t>(middle),
                                 [dimension](LightBound const& a, LightBound const& b) {
                                     float const left = axis(a.center, dimension), right = axis(b.center, dimension);
                                     return left == right ? a.index < b.index : left < right;
                                 });
        append_tree(lights.first(middle), nodes);
        append_tree(lights.subspan(middle), nodes);
    }
    nodes[root] = {.minimum = bounds_minimum,
                   .light_index = leaf ? lights.front().index : invalid_light_index,
                   .maximum = bounds_maximum,
                   .next = static_cast<std::uint32_t>(nodes.size())};
}

bool contains(LightTreeNode const& node, Point const& position) {
    return position.x >= node.minimum.x && position.x <= node.maximum.x && position.y >= node.minimum.y && position.y <= node.maximum.y &&
           position.z >= node.minimum.z && position.z <= node.maximum.z;
}
} // namespace

std::vector<LightTreeNode> build_light_tree(std::span<AnalyticLight const> lights) {
    // A binary hierarchy needs at most 2N-1 nodes; UINT32_MAX is the escape sentinel.
    if (lights.size() > (static_cast<std::uint64_t>(invalid_light_index) + 1U) / 2U) {
        throw std::length_error("The light hierarchy exceeds 32-bit node addressing.");
    }
    std::vector<LightTreeNode> nodes;
    if (lights.empty()) {
        return nodes;
    }
    nodes.reserve(lights.size() * 2U - 1U);
    std::vector<LightBound> local;
    local.reserve(lights.size());
    for (std::size_t index = 0U; index < lights.size(); ++index) {
        auto const row = static_cast<std::uint32_t>(index);
        if (auto const bound = local_bound(lights[index], row)) {
            local.push_back(*bound);
        } else {
            constexpr float limit = std::numeric_limits<float>::max();
            nodes.push_back({.minimum = {-limit, -limit, -limit},
                             .light_index = row,
                             .maximum = {limit, limit, limit},
                             .next = static_cast<std::uint32_t>(nodes.size() + 1U)});
        }
    }
    if (!local.empty()) {
        append_tree(local, nodes);
    }
    for (auto& node : nodes) {
        if (node.next == nodes.size()) {
            node.next = invalid_light_index;
        }
    }
    return nodes;
}

LightTreeIterator::LightTreeIterator(std::span<LightTreeNode const> nodes, Point position)
    : nodes_(nodes), position_(position), cursor_(nodes.empty() ? invalid_light_index : 0U), cull_(finite(position)) {
    if (nodes.size() > invalid_light_index) {
        throw std::length_error("The light hierarchy exceeds 32-bit node addressing.");
    }
}

std::optional<std::uint32_t> LightTreeIterator::next() {
    while (cursor_ != invalid_light_index) {
        if (cursor_ >= nodes_.size()) {
            throw std::invalid_argument("A light hierarchy node is out of bounds.");
        }
        auto const  node_index = cursor_;
        auto const& node = nodes_[node_index];
        if (node.next != invalid_light_index && (node.next <= node_index || node.next >= nodes_.size())) {
            throw std::invalid_argument("A light hierarchy escape must advance to a valid node.");
        }
        ++visited_nodes_;
        bool const inside = !cull_ || contains(node, position_);
        if (!inside || node.light_index != invalid_light_index) {
            cursor_ = node.next;
            if (inside) {
                return node.light_index;
            }
        } else {
            if (node_index + 1U >= nodes_.size()) {
                throw std::invalid_argument("An internal light hierarchy node has no children.");
            }
            ++cursor_;
        }
    }
    return {};
}
} // namespace tajs::renderer
