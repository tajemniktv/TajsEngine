#include "engine/assets/mesh_asset.h"
#include "engine/entity_graph/entity_graph.h"
#include "engine/renderer/transport/packed_tangent.h"
#include "tests/support/environment.h"

#include <cmath>
#include <limits>
#include <numbers>
#include <stdexcept>

namespace {
using namespace tajs;
using namespace DirectX;

// DirectXMath supplies the values under test only. Expectations below use
// hand-derived axes, homogeneous coordinates and scalar double arithmetic.
void check_vector(FXMVECTOR actual, double x, double y, double z, double w) {
    constexpr double tolerance = 4e-6;
    EXPECT_NEAR(XMVectorGetX(actual), x, tolerance);
    EXPECT_NEAR(XMVectorGetY(actual), y, tolerance);
    EXPECT_NEAR(XMVectorGetZ(actual), z, tolerance);
    EXPECT_NEAR(XMVectorGetW(actual), w, tolerance);
}

TEST(RendererL0Coordinates, DirectionsAndTranslatedView) {
    scene::Camera c;
    c.position = {3, -2, 5};
    c.yaw = std::numbers::pi_v<float> / 2;
    c.pitch = std::numbers::pi_v<float> / 6;
    const auto h = std::sqrt(3.) / 2;
    check_vector(c.forward(), h, .5, 0, 0);
    // Right is -Z. Positive quarter roll puts the previous up on camera X.
    c.roll = std::numbers::pi_v<float> / 2;
    const auto view = c.view();
    check_vector(XMVector4Transform(XMVectorSet(3, -2, 5, 1), view), 0, 0, 0, 1);
    check_vector(XMVector4Transform(XMVectorSet(1, 0, 0, 0), view), -.5, 0, h, 0);
    check_vector(XMVector4Transform(XMVectorSet(0, 1, 0, 0), view), h, 0, .5, 0);
    check_vector(XMVector4Transform(XMVectorSet(0, 0, 1, 0), view), 0, 1, 0, 0);
    c.move(2, 3, 4);
    EXPECT_NEAR(c.position.x, 3 + 2 * h, 1e-6);
    EXPECT_NEAR(c.position.y, 3, 1e-6);
    EXPECT_NEAR(c.position.z, 2, 1e-6);
}

TEST(RendererL0Coordinates, VerticalViewKeepsYawDefinedRight) {
    scene::Camera c;
    for (float sign : {-1.F, 1.F}) {
        c.pitch = sign * std::numbers::pi_v<float> / 2;
        check_vector(XMVector4Transform(XMVectorSet(1, 2, 3, 1), c.view()), 1, -3 * sign, 2 * sign, 1);
    }
}

TEST(RendererL0Coordinates, PerspectiveClipAndInfiniteFar) {
    scene::Camera c;
    c.vertical_fov_degrees = 90;
    c.near_distance_m = .5F;
    c.far_distance_m = 8;
    const auto p = c.projection(2);
    check_vector(XMVector4Transform(XMVectorSet(1, .5F, .5F, 1), p), .5, .5, 0, .5);
    check_vector(XMVector4Transform(XMVectorSet(-16, -8, 8, 1), p), -8, -8, 8, 8);
    // At 2 m the reciprocal-depth fraction is (2 - 1/2)/(2 - 1/8).
    check_vector(XMVector3TransformCoord(XMVectorSet(2, 1, 2, 1), p), .5, .5, .8, 1);
    EXPECT_LT(XMVectorGetZ(XMVector4Transform(XMVectorSet(0, 0, .25F, 1), p)), 0);
    EXPECT_LT(XMVectorGetW(XMVector4Transform(XMVectorSet(0, 0, -1, 1), p)), 0);
    c.aspect_ratio = 1;
    c.reflected_y = true;
    c.far_distance_m = 0;
    check_vector(XMVector3TransformCoord(XMVectorSet(2, 1, 2, 1), c.projection(2)), 1, -.5, .75, 1);
    check_vector(XMVector3TransformCoord(XMVectorSet(0, 0, 1024, 1), c.projection(2)), 0, 0, 1. - 1. / 2048, 1);
}

TEST(RendererL0Coordinates, OrthographicLinearDepth) {
    scene::Camera c;
    c.projection_kind = scene::CameraProjection::Orthographic;
    c.orthographic_width_m = 8;
    c.orthographic_height_m = 2;
    c.near_distance_m = 1;
    c.far_distance_m = 9;
    c.reflected_y = true;
    const auto p = c.projection(1);
    for (float z : {1.F, 3.F, 9.F, 11.F})
        check_vector(XMVector4Transform(XMVectorSet(4, 1, z, 1), p), 1, -1, (z - 1.) / 8., 1);
}

TEST(RendererL0Coordinates, MirroredUvTriangle) {
    for (float sign : {-1.F, 1.F}) {
        assets::MeshAsset mesh;
        mesh.texcoord_mask = 1;
        // The U derivative follows (3,4,0), V follows (-4,3,0).
        // Reversing U reverses both the tangent and frame handedness.
        mesh.vertices = {{.position = {0, 0, 0}, .normal = {0, 0, 1}, .uv = {0, 0}},
                         {.position = {3, 4, 0}, .normal = {0, 0, 1}, .uv = {sign, 0}},
                         {.position = {-4, 3, 0}, .normal = {0, 0, 1}, .uv = {0, 1}}};
        mesh.indices = {0, 1, 2};
        assets::generate_tangents(mesh);
        ASSERT_EQ(mesh.vertices.size(), 3U);
        for (auto const& vertex : mesh.vertices)
            check_vector(XMLoadFloat4(&vertex.tangent), .6 * sign, .8 * sign, 0, sign);
        mesh.indices[2] = 3;
        EXPECT_THROW(assets::generate_tangents(mesh), std::invalid_argument);
    }
}

TEST(RendererL0Coordinates, PackedTangentKnownWordsAndInvalidInputs) {
    using renderer::pack_ray_tangent;
    using renderer::unpack_ray_tangent;
    EXPECT_EQ(pack_ray_tangent({0, 0, 1, 1}), 0x40000000U);
    EXPECT_EQ(pack_ray_tangent({-1, 0, 0, -1}), 0xc0004001U);
    EXPECT_EQ(pack_ray_tangent({0, 0, -1, 1}), 0x5fffbfffU);
    const auto south = unpack_ray_tangent(0xdfffbfffU);
    check_vector(XMLoadFloat4(&south), 0, 0, -1, -1);
    // Octahedral fold of (1,-1,-1) is (2/3,-2/3), both exact SNORM15 codes.
    constexpr auto diagonal = 0x40000000U | 10922U | ((32768U - 10922U) << 15U);
    EXPECT_EQ(pack_ray_tangent({2, -2, -2, 1}), diagonal);
    const auto decoded = unpack_ray_tangent(diagonal);
    const auto q = 1. / std::sqrt(3.);
    check_vector(XMLoadFloat4(&decoded), q, -q, -q, 1);
    EXPECT_EQ(pack_ray_tangent({0, 0, 0, 1}), 0U);
    EXPECT_EQ(pack_ray_tangent({1, 0, 0, 0}), 0U);
    EXPECT_EQ(pack_ray_tangent({0, std::numeric_limits<float>::quiet_NaN(), 0, 1}), 0U);
    const auto invalid = unpack_ray_tangent(0x80000001U);
    check_vector(XMLoadFloat4(&invalid), 0, 0, 0, 0);
}
} // namespace
