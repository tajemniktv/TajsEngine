#pragma once

#include "engine/renderer/geometry/scene.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace tajs::renderer {

inline constexpr std::uint32_t ray_bvh_leaf_flag = 0x8000'0000;

struct RayBvhNode {
    DirectX::XMFLOAT3 minimum;
    std::uint32_t left_or_first;
    DirectX::XMFLOAT3 maximum;
    std::uint32_t right_or_count;
};

struct RayTriangle {
    DirectX::XMFLOAT4 a;
    DirectX::XMFLOAT4 b;
    DirectX::XMFLOAT4 c;
};

static_assert(sizeof(RayBvhNode) == 32);
static_assert(offsetof(RayBvhNode, left_or_first) == 12);
static_assert(offsetof(RayBvhNode, maximum) == 16);
static_assert(offsetof(RayBvhNode, right_or_count) == 28);
static_assert(sizeof(RayTriangle) == 48);

struct RayBvh {
    std::vector<RayBvhNode> nodes;
    std::vector<RayTriangle> triangles;
};

// Root is node zero. A leaf's high bit marks a range into triangles.
RayBvh build_ray_bvh(std::span<const Vertex> corners);

} // namespace tajs::renderer
