#include "tests/support/environment.h"
#include "engine/assets/decomposition.h"
#include "engine/assets/collision.h"
#include "engine/assets/derived_data.h"
#include <fstream>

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

TEST(PhysicsDecomposition, EmptyCutoutChunksDoNotProducePrimitiveCollision) {
    using namespace tajs::assets;
    auto mesh = std::make_shared<MeshAsset>();
    mesh->vertices.resize(3);
    mesh->max = {1, 1, 1};
    for (auto mode : {SharedCollision::Bounds, SharedCollision::Sphere}) {
        StaticMeshAsset source{.primitives = {{.mesh = mesh}}, .collision = mode};
        EXPECT_FALSE(require_collision(source));
    }
}

TEST(PhysicsDecomposition, PersistentProductsFollowGeometryAndPolicyAndRecoverFromCorruption) {
    using namespace tajs::assets;
    tajs::test::TestDirectory dir;
    struct RestoreOptions {
        DerivedDataOptions previous = derived_data_options();
        ~RestoreOptions() { set_derived_data_options(previous); }
    } restore;
    DerivedDataOptions const cache{.directory = dir.path() / "products"};
    set_derived_data_options(cache);

    auto make = [](SharedCollision mode, float offset, float uv) {
        auto mesh = std::make_shared<MeshAsset>();
        mesh->min = {offset, 0, 0};
        mesh->max = {2 + offset, 2, 1};
        for (auto corner : elbow()) {
            corner.x += offset;
            mesh->indices.push_back(static_cast<unsigned>(mesh->vertices.size()));
            mesh->vertices.push_back({.position = corner, .uv = {uv, 0}});
        }
        return StaticMeshAsset{.primitives = {{.mesh = mesh}}, .collision = mode};
    };
    for (auto mode :
         {SharedCollision::Compound, SharedCollision::ConvexHull, SharedCollision::MeshTriangles, SharedCollision::SimplifiedMesh}) {
        auto before = derived_data_usage(cache);
        auto first = require_collision(make(mode, 0, 0));
        ASSERT_TRUE(first);
        auto bytes = derived_data_usage(cache);
        ASSERT_GT(bytes, before);
        auto second = require_collision(make(mode, 0, 1));
        ASSERT_TRUE(second);
        EXPECT_NE(first, second);
        EXPECT_EQ(bytes, derived_data_usage(cache));
        EXPECT_EQ(first->parts, second->parts);
        EXPECT_EQ(first->dynamic, second->dynamic);
        EXPECT_EQ(first->geometry.triangles.size(), second->geometry.triangles.size());
        auto hit = second->cast({.5F, 1.5F, 2}, {0, 0, -2});
        ASSERT_TRUE(hit);
        EXPECT_NEAR(*hit, .5F, .001F);
        auto moved = require_collision(make(mode, 5, 0));
        ASSERT_TRUE(moved);
        EXPECT_GT(derived_data_usage(cache), bytes);
        EXPECT_FALSE(moved->cast({.5F, 1.5F, 2}, {0, 0, -2}));
    }
    ASSERT_GT(clear_derived_data(cache), 0U);
    auto source = make(SharedCollision::Compound, 0, 0);
    ASSERT_TRUE(require_collision(source));
    auto bytes = derived_data_usage(cache);
    ASSERT_GT(bytes, 0U);
    for (auto const& entry : std::filesystem::directory_iterator(cache.directory)) {
        if (entry.path().extension() == ".product") {
            std::ofstream(entry.path(), std::ios::binary | std::ios::trunc) << "broken";
        }
    }
    ASSERT_LT(derived_data_usage(cache), bytes);
    auto repaired = require_collision(make(SharedCollision::Compound, 0, 0));
    ASSERT_TRUE(repaired);
    EXPECT_EQ(repaired->parts, 2U);
    EXPECT_EQ(derived_data_usage(cache), bytes);
    ASSERT_GT(clear_derived_data(cache), 0U);
    EXPECT_TRUE(request_collision(source, true).get());
    EXPECT_EQ(derived_data_usage(cache), bytes);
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
