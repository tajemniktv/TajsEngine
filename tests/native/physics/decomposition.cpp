#include "tests/support/environment.h"
#include "engine/assets/decomposition.h"
#include "engine/assets/collision.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace {
using DirectX::XMFLOAT3;
using tajs::assets::decompose;

std::vector<XMFLOAT3> elbow() {
    // Extrude an L. The interior quadrant must remain empty.
    std::array<XMFLOAT3, 12> points{{{0, 0, 0}, {2, 0, 0}, {2, 1, 0}, {1, 1, 0}, {1, 2, 0}, {0, 2, 0}}};
    for (unsigned i = 0; i < 6; ++i) {
        points[i + 6] = {points[i].x, points[i].y, 1};
    }
    std::vector<XMFLOAT3> faces;
    auto triangle = [&](unsigned a, unsigned b, unsigned c) { faces.insert(faces.end(), {points[a], points[b], points[c]}); };
    for (unsigned i = 0; i < 6; ++i) {
        unsigned const j = (i + 1) % 6;
        triangle(i, j, j + 6);
        triangle(i, j + 6, i + 6);
    }
    for (auto face : std::array<std::array<unsigned, 3>, 4>{{{0, 1, 3}, {1, 2, 3}, {0, 3, 5}, {3, 4, 5}}}) {
        auto [a, b, c] = face;
        triangle(c, b, a);
        triangle(a + 6, b + 6, c + 6);
    }
    return faces;
}

TEST(PhysicsDecomposition, CookedCompoundPreservesNotchThatSingleHullFills) {
    using namespace tajs::assets;
    auto mesh = std::make_shared<MeshAsset>();
    mesh->max = {2, 2, 1};
    for (auto corner : elbow()) {
        mesh->indices.push_back(static_cast<unsigned>(mesh->vertices.size()));
        mesh->vertices.push_back({.position = corner});
    }
    StaticMeshAsset source{.primitives = {{.mesh = mesh}}, .collision = SharedCollision::Compound};
    auto            pending = request_collision(source);
    auto            compound = require_collision(source);
    ASSERT_NE(compound, nullptr);
    EXPECT_EQ(compound, pending.get());
    EXPECT_TRUE(compound->dynamic);
    EXPECT_EQ(compound->parts, 2U);
    EXPECT_FALSE(compound->cast({1.25F, 1.25F, 2}, {0, 0, -2}));
    for (auto start : {XMFLOAT3{.5F, 1.5F, 2}, XMFLOAT3{1.5F, .5F, 2}}) {
        auto hit = compound->cast(start, {0, 0, -2});
        ASSERT_TRUE(hit);
        EXPECT_NEAR(*hit, .5F, .001F);
    }
    source.collision = SharedCollision::ConvexHull;
    auto hull = require_collision(source);
    ASSERT_NE(hull, nullptr);
    EXPECT_NE(hull, compound);
    EXPECT_EQ(hull->parts, 1U);
    EXPECT_TRUE(hull->cast({1.25F, 1.25F, 2}, {0, 0, -2}));
}

TEST(PhysicsDecomposition, ConcaveSolidRetainsOpeningWithEitherWinding) {
    auto soup = elbow();
    for (unsigned i = 0; i < 2; ++i) {
        auto hulls = decompose(soup);
        ASSERT_EQ(hulls.size(), 2U);
        for (auto const& hull : hulls) {
            EXPECT_GE(hull.size(), 8U);
            EXPECT_TRUE(std::ranges::all_of(hull, [](auto p) { return p.x <= 1; }) ||
                        std::ranges::all_of(hull, [](auto p) { return p.y <= 1; }));
        }
        for (auto corner : soup) {
            EXPECT_TRUE(std::ranges::any_of(hulls, [&](auto const& hull) {
                return std::ranges::any_of(hull, [&](auto p) { return p.x == corner.x && p.y == corner.y && p.z == corner.z; });
            }));
        }
        std::ranges::reverse(soup);
    }
}

TEST(PhysicsDecomposition, RotatedCoplanarCornersStayOnSolidSide) {
    for (float angle : {.1F, .3F, .5F, .7F, 1.3F, 1.8F, 2.1F, 2.8F}) {
        auto        soup = elbow();
        float const c = std::cos(angle), s = std::sin(angle);
        for (auto& p : soup) {
            p = {12.7F + c * p.x - s * p.y, -21.2F + s * p.x + c * p.y, p.z};
        }
        auto hulls = decompose(soup);
        ASSERT_EQ(hulls.size(), 2U) << angle;
        for (auto const& hull : hulls) {
            EXPECT_TRUE(std::ranges::all_of(hull, [&](auto p) { return c * (p.x - 12.7F) + s * (p.y + 21.2F) <= 1.0001F; }) ||
                        std::ranges::all_of(hull, [&](auto p) { return -s * (p.x - 12.7F) + c * (p.y + 21.2F) <= 1.0001F; }))
                << angle;
        }
    }
}

TEST(PhysicsDecomposition, DisconnectedOpenMeshesAndInvalidSoup) {
    std::vector<XMFLOAT3> soup;
    for (unsigned i = 0; i < 32; ++i) {
        float const x = float(i) * 2;
        soup.insert(soup.end(), {{x, 0, 0}, {x + 1, 0, 0}, {x, 1, 0}});
    }
    auto hulls = decompose(soup);
    ASSERT_EQ(hulls.size(), 32U);
    for (unsigned i = 0; i < 32; ++i) {
        ASSERT_EQ(hulls[i].size(), 3U);
        EXPECT_EQ(hulls[i].front().x, float(i) * 2);
    }
    soup.insert(soup.end(), {{65, 0, 0}, {66, 0, 0}, {65, 1, 0}});
    EXPECT_THROW(static_cast<void>(decompose(soup)), std::invalid_argument);
    soup.resize(3);
    soup.front().x = std::numeric_limits<float>::quiet_NaN();
    EXPECT_THROW(static_cast<void>(decompose(soup)), std::invalid_argument);
    soup.clear();
    EXPECT_THROW(static_cast<void>(decompose(soup)), std::invalid_argument);
}
}
