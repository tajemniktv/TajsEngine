#pragma once

#include <DirectXMath.h>

#include <cmath>
#include <optional>

namespace tajs::geometry {

struct TriangleHit {
    float             distance;
    DirectX::XMFLOAT2 barycentrics; // Weights of B and C. A has weight 1 - B - C.
    bool              front_face;
};

// Two-sided Möller–Trumbore in the caller's space. The interval includes
// both endpoints. Use the hit weights directly for attribute interpolation.
inline std::optional<TriangleHit> intersect_triangle(DirectX::XMFLOAT3 const& ray_origin, DirectX::XMFLOAT3 const& ray_direction,
                                                     DirectX::XMFLOAT3 const& vertex_a, DirectX::XMFLOAT3 const& vertex_b,
                                                     DirectX::XMFLOAT3 const& vertex_c, float minimum, float maximum,
                                                     float barycentric_tolerance) {
    using namespace DirectX;
    auto const  a = XMLoadFloat3(&vertex_a);
    auto const  edge_ab = XMLoadFloat3(&vertex_b) - a;
    auto const  edge_ac = XMLoadFloat3(&vertex_c) - a;
    auto const  direction = XMLoadFloat3(&ray_direction);
    auto const  perpendicular = XMVector3Cross(direction, edge_ac);
    float const determinant = XMVectorGetX(XMVector3Dot(edge_ab, perpendicular));
    if (determinant == 0.0F || !std::isfinite(determinant)) {
        return std::nullopt;
    }
    auto const  origin = XMLoadFloat3(&ray_origin) - a;
    auto const  origin_cross = XMVector3Cross(origin, edge_ab);
    float const u = XMVectorGetX(XMVector3Dot(origin, perpendicular)) / determinant;
    float const v = XMVectorGetX(XMVector3Dot(direction, origin_cross)) / determinant;
    float const t = XMVectorGetX(XMVector3Dot(edge_ac, origin_cross)) / determinant;
    if (!(u >= -barycentric_tolerance && v >= -barycentric_tolerance && u + v <= 1.F + barycentric_tolerance && t >= minimum &&
          t <= maximum) ||
        !std::isfinite(t)) {
        return std::nullopt;
    }
    return TriangleHit{t, {u, v}, determinant > 0.F};
}

} // namespace tajs::geometry
