#pragma once

#include <DirectXMath.h>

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
    DirectX::XMFLOAT3 a;
    float alpha_threshold;
    DirectX::XMFLOAT3 b;
    std::uint32_t alpha_texture;
    DirectX::XMFLOAT3 c;
    std::int32_t front_sign;
    DirectX::XMFLOAT2 uv_a, uv_b, uv_c;
    DirectX::XMFLOAT2 padding;
};

static_assert(sizeof(RayBvhNode) == 32);
static_assert(offsetof(RayBvhNode, left_or_first) == 12);
static_assert(offsetof(RayBvhNode, maximum) == 16);
static_assert(offsetof(RayBvhNode, right_or_count) == 28);
static_assert(sizeof(RayTriangle) == 80);
static_assert(offsetof(RayTriangle, uv_a) == 48);

struct RayBvh {
    std::vector<RayBvhNode> nodes;
    std::vector<RayTriangle> triangles;
};

// Root is node zero. A leaf's high bit marks a range into triangles.
RayBvh build_ray_bvh(std::span<const RayTriangle> triangles);

} // namespace tajs::renderer
