#include "engine/assets/mesh_asset.h"
#include "engine/entity_graph/entity_graph.h"
#include "engine/renderer/transport/packed_tangent.h"
#include "engine/renderer/transport/ray_acceleration.h"
#include "tests/support/environment.h"

#include <array>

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
TEST(RendererMaterialCoordinates, MirroredUvSeamAndTranslatedRamp) {
    // Two planar charts with U = abs(x - .25), V = y, sharing a vertical seam.
    assets::MeshAsset mesh;
    for (float sign : {-1.F, 1.F}) {
        for (XMFLOAT2 uv : {XMFLOAT2{0, 0}, XMFLOAT2{1, 0}, XMFLOAT2{0, 1}}) {
            mesh.vertices.push_back({.position = {.25F + sign * uv.x, uv.y, 0}, .normal = {0, 0, 1}, .uv = uv});
        }
    }
    mesh.indices = {0, 2, 1, 3, 4, 5};
    mesh.texcoord_mask = 1;
    assets::generate_tangents(mesh);
    auto                      blas = renderer::build_ray_blas(mesh.vertices, mesh.indices);
    renderer::RayAcceleration scene;
    for (float dx : {0.F, 2.F}) {
        XMFLOAT4X4 transform;
        XMStoreFloat4x4(&transform, XMMatrixTranslation(dx, 0, 0));
        std::array const inputs{renderer::RayInstanceInput{blas, transform}};
        scene.set_instances(inputs);
        for (float offset : {-.001953125F, 0.F, .001953125F}) {
            SCOPED_TRACE(dx);
            SCOPED_TRACE(offset);
            float x = .25F + dx + offset;
            auto  hit = scene.trace_nearest({{x, .25F, 1}, {0, 0, -1}, 0, 2});
            ASSERT_TRUE(hit);
            auto const& tri = scene.triangle(*hit);
            auto        u = hit->barycentrics.x, v = hit->barycentrics.y;
            auto        interpolate = [&](float a, float b, float c) { return a + (b - a) * u + (c - a) * v; };
            float       object_x = interpolate(tri.a.x, tri.b.x, tri.c.x);
            EXPECT_NEAR(object_x, .25F + offset, 1e-6);
            EXPECT_NEAR(interpolate(tri.uv0_a.x, tri.uv0_b.x, tri.uv0_c.x), std::abs(offset), 1e-6);
            ASSERT_LT(hit->instance, scene.instances().size());
            auto local =
                XMVector3TransformCoord(XMVectorSet(x, .25F, 0, 1), XMLoadFloat4x4(&scene.instances()[hit->instance].world_to_local));
            check_vector(local, .25 + offset, .25, 0, 1);
            if (offset == 0)
                continue; // Either triangle owns the exact seam.
            float sign = offset < 0 ? -1.F : 1.F;
            for (auto packed : {tri.tangent_a, tri.tangent_b, tri.tangent_c}) {
                auto t = renderer::unpack_ray_tangent(packed);
                check_vector(XMLoadFloat4(&t), sign, 0, 0, sign);
                // B = handedness * cross(+Z,T). Both charts must map +V to +Y.
                EXPECT_NEAR(-t.y * t.w, 0, 1e-6);
                EXPECT_NEAR(t.x * t.w, 1, 1e-6);
            }
        }
    }
}

TEST(RendererMaterialCoordinates, ShadingOnlyAndDisplacedHeightRamp) {
    // Supply the two evaluated representations directly. Neither the material
    // graph nor a displacement tessellator is involved in this geometry gate.
    std::array const          rest{XMFLOAT3{0, 0, 0}, XMFLOAT3{4, 0, 0}, XMFLOAT3{0, 4, 0}};
    std::array const          indices{0U, 1U, 2U};
    renderer::RayAcceleration scene;
    for (bool displaced : {false, true}) {
        SCOPED_TRACE(displaced);
        std::array<assets::MeshVertex, 3> vertices{};
        for (unsigned i = 0; i < 3; ++i) {
            auto p = rest[i];
            if (displaced)
                p.z = .25F * p.x;
            vertices[i].position = p;
            vertices[i].normal = {-.25F, 0, 1};
        }
        auto       blas = renderer::build_ray_blas(vertices, indices, rest);
        XMFLOAT4X4 identity;
        XMStoreFloat4x4(&identity, XMMatrixIdentity());
        std::array const inputs{renderer::RayInstanceInput{blas, identity}};
        scene.set_instances(inputs);
        ASSERT_FALSE(blas->nodes().empty());
        ASSERT_FALSE(scene.tlas_nodes().empty());
        for (auto const& bounds : {blas->nodes().front(), scene.tlas_nodes().front()}) {
            EXPECT_NEAR(bounds.minimum.z, 0, 1e-6);
            EXPECT_NEAR(bounds.maximum.z, displaced ? 1 : 0, 1e-6);
        }
        auto hit = scene.trace_nearest({{2, 1, 2}, {0, 0, -1}, 0, 3});
        ASSERT_TRUE(hit);
        EXPECT_NEAR(hit->distance, displaced ? 1.5 : 2., 1e-6);
        EXPECT_NEAR(hit->barycentrics.x, .5, 1e-6);
        EXPECT_NEAR(hit->barycentrics.y, .25, 1e-6);
        auto const& t = scene.triangle(*hit);
        // Signed octahedral XY of the ramp normal is (-1/5,0).
        for (auto n : {t.normal_a, t.normal_b, t.normal_c})
            EXPECT_EQ(n, static_cast<std::uint16_t>(-6553));
        auto   a = XMLoadFloat3(&t.a);
        auto   face = XMVector3Normalize(XMVector3Cross(XMVectorSubtract(XMLoadFloat3(&t.b), a), XMVectorSubtract(XMLoadFloat3(&t.c), a)));
        double scale = displaced ? 1. / std::sqrt(17.) : 1.;
        check_vector(face, displaced ? -scale : 0., 0, displaced ? 4 * scale : 1., 0);
        auto prior =
            XMVectorAdd(XMVectorScale(XMLoadFloat3(&t.previous_a), .25F),
                        XMVectorAdd(XMVectorScale(XMLoadFloat3(&t.previous_b), .5F), XMVectorScale(XMLoadFloat3(&t.previous_c), .25F)));
        check_vector(prior, 2, 1, 0, 0);
    }
}
} // namespace
