#include "engine/renderer/transport/ray_bvh.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace tajs::renderer {
namespace {

using DirectX::XMFLOAT3;
using DirectX::XMFLOAT4;

constexpr unsigned max_leaf_triangles = 4;
constexpr unsigned max_depth = 31;

struct TriangleBounds {
    XMFLOAT3 minimum;
    XMFLOAT3 maximum;
    XMFLOAT3 center;
    std::uint32_t source;
};

struct BoundsAccumulator {
    XMFLOAT3 minimum{std::numeric_limits<float>::infinity(), std::numeric_limits<float>::infinity(),
                     std::numeric_limits<float>::infinity()};
    XMFLOAT3 maximum{-std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(),
                     -std::numeric_limits<float>::infinity()};

    void extend(const XMFLOAT3 &low, const XMFLOAT3 &high) {
        minimum.x = std::min(minimum.x, low.x);
        minimum.y = std::min(minimum.y, low.y);
        minimum.z = std::min(minimum.z, low.z);
        maximum.x = std::max(maximum.x, high.x);
        maximum.y = std::max(maximum.y, high.y);
        maximum.z = std::max(maximum.z, high.z);
    }
};

float component(const XMFLOAT3 &point, unsigned axis) {
    switch (axis) {
        case 0: return point.x;
        case 1: return point.y;
        default: return point.z;
    }
}

XMFLOAT4 triangle_corner(const XMFLOAT3 &point) {
    return {point.x, point.y, point.z, 0.0f};
}

std::uint32_t write_node(RayBvh &bvh, std::span<const Vertex> corners,
                         std::span<TriangleBounds> primitives, unsigned depth) {
    BoundsAccumulator bounds;
    BoundsAccumulator centers;
    for (const auto &triangle : primitives) {
        bounds.extend(triangle.minimum, triangle.maximum);
        centers.extend(triangle.center, triangle.center);
    }

    const auto node = static_cast<std::uint32_t>(bvh.nodes.size());
    bvh.nodes.push_back({bounds.minimum, 0, bounds.maximum, 0});
    const auto count = static_cast<std::uint32_t>(primitives.size());
    if (count <= max_leaf_triangles || depth >= max_depth) {
        std::ranges::sort(primitives, {}, &TriangleBounds::source);
        bvh.nodes[node].left_or_first = static_cast<std::uint32_t>(bvh.triangles.size());
        bvh.nodes[node].right_or_count = ray_bvh_leaf_flag | count;
        for (const auto &triangle : primitives) {
            const auto start = static_cast<std::size_t>(triangle.source) * 3;
            bvh.triangles.push_back({triangle_corner(corners[start].position),
                                     triangle_corner(corners[start + 1].position),
                                     triangle_corner(corners[start + 2].position)});
        }
        return node;
    }

    const XMFLOAT3 extent{centers.maximum.x - centers.minimum.x, centers.maximum.y - centers.minimum.y,
                          centers.maximum.z - centers.minimum.z};
    const unsigned horizontal_axis = extent.x >= extent.y ? 0 : 1;
    const unsigned axis = component(extent, horizontal_axis) >= extent.z ? horizontal_axis : 2;
    const auto middle = primitives.size() / 2;
    std::ranges::nth_element(primitives, primitives.begin() + middle, [axis](const auto &a, const auto &b) {
        const float a_center = component(a.center, axis);
        const float b_center = component(b.center, axis);
        return a_center < b_center || (a_center == b_center && a.source < b.source);
    });
    const auto left = write_node(bvh, corners, primitives.first(middle), depth + 1);
    const auto right = write_node(bvh, corners, primitives.subspan(middle), depth + 1);
    bvh.nodes[node].left_or_first = left;
    bvh.nodes[node].right_or_count = right;
    return node;
}

} // namespace

RayBvh build_ray_bvh(std::span<const Vertex> corners) {
    if (corners.size() % 3 != 0) {
        throw std::invalid_argument("A ray BVH requires a complete triangle stream.");
    }
    const auto triangle_count = corners.size() / 3;
    if (triangle_count > ray_bvh_leaf_flag / 2) {
        throw std::length_error("The triangle stream exceeds the ray BVH index range.");
    }

    RayBvh bvh;
    if (!triangle_count) {
        return bvh;
    }

    std::vector<TriangleBounds> primitives;
    primitives.reserve(triangle_count);
    for (std::uint32_t index = 0; index < triangle_count; ++index) {
        BoundsAccumulator bounds;
        const auto start = static_cast<std::size_t>(index) * 3;
        for (const auto &corner : corners.subspan(start, 3)) {
            const auto &point = corner.position;
            if (!std::isfinite(point.x) || !std::isfinite(point.y) || !std::isfinite(point.z)) {
                throw std::invalid_argument("Ray triangles require finite positions.");
            }
            bounds.extend(point, point);
        }
        const XMFLOAT3 center{bounds.minimum.x * 0.5f + bounds.maximum.x * 0.5f,
                              bounds.minimum.y * 0.5f + bounds.maximum.y * 0.5f,
                              bounds.minimum.z * 0.5f + bounds.maximum.z * 0.5f};
        primitives.push_back({bounds.minimum, bounds.maximum, center, index});
    }

    bvh.triangles.reserve(triangle_count);
    bvh.nodes.reserve(triangle_count / 2 + 1);
    write_node(bvh, corners, primitives, 0);
    return bvh;
}

} // namespace tajs::renderer
