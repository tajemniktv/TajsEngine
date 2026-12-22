#include "tests/support/environment.h"
#include "engine/renderer/transport/ray_acceleration.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <random>
#include <stdexcept>

namespace {
using namespace DirectX;
using namespace tajs::renderer;
using tajs::assets::MeshVertex;
using tajs::scene::RayBuildMethod;

constexpr std::array methods{RayBuildMethod::Median, RayBuildMethod::BinnedSah, RayBuildMethod::Morton};

struct MeshFixture {
    std::vector<MeshVertex>    vertices;
    std::vector<std::uint32_t> indices;
};

struct WorldFixture {
    const MeshFixture* mesh;
    XMFLOAT4X4         transform;
};

using tajs::test::require;

XMFLOAT4X4 store(XMMATRIX matrix) {
    XMFLOAT4X4 result;
    XMStoreFloat4x4(&result, matrix);
    return result;
}

MeshFixture make_mesh(unsigned count) {
    MeshFixture mesh;
    for (unsigned index = 0; index < count; ++index) {
        const float x = float(index % 3) * 3 - 3;
        const float y = float(index / 3) * 2 - 1;
        const float z = float(index % 2) * 0.6f;
        const auto  base = static_cast<std::uint32_t>(mesh.vertices.size());
        const auto  a = MeshVertex{.position = {x, y, z}, .uv = {0.1f, 0.2f}, .uv1 = {0.7f, 0.2f}};
        const auto  b = MeshVertex{.position = {x + 1.1f, y, z}, .uv = {1, 0}, .uv1 = {0.8f, 0.6f}};
        const auto  c = MeshVertex{.position = {x, y + 1.4f, z}, .uv = {0, 1}, .uv1 = {0.7f, 0.9f}};
        mesh.vertices.insert(mesh.vertices.end(), {a, b, c});
        mesh.indices.insert(mesh.indices.end(), {base, base + 1, base + 2});
    }
    return mesh;
}

void check_tree(RayBlas const& blas, std::size_t triangle_count) {
    auto const nodes = blas.nodes();
    auto const triangles = blas.triangles();
    require(triangles.size() == triangle_count, "wrong BLAS triangle count");
    std::vector<bool> seen(triangle_count);
    std::size_t       next_node = 0, next_triangle = 0;
    auto const        visit = [&](auto const& self, unsigned depth) -> void {
        require(depth <= 31U && next_node < nodes.size(), "invalid node or traversal depth");
        auto const& node = nodes[next_node++];
        for (auto corner : {node.minimum, node.maximum}) {
            require(std::isfinite(corner.x) && std::isfinite(corner.y) && std::isfinite(corner.z), "nonfinite BLAS bounds");
        }
        auto const contains = [&](XMFLOAT3 const& point) {
            return node.minimum.x <= point.x && point.x <= node.maximum.x && node.minimum.y <= point.y && point.y <= node.maximum.y &&
                   node.minimum.z <= point.z && point.z <= node.maximum.z;
        };
        if ((node.right_or_count & ray_bvh_leaf_flag) == 0U) {
            for (auto child : {node.left_or_first, node.right_or_count}) {
                require(child == next_node && child < nodes.size(), "children must be in strict preorder");
                require(contains(nodes[child].minimum) && contains(nodes[child].maximum), "parent does not contain child bounds");
                self(self, depth + 1U);
            }
            return;
        }
        auto const count = node.right_or_count & ~ray_bvh_leaf_flag;
        require(node.left_or_first == next_triangle && count > 0U && count <= 4U && next_triangle + count <= triangles.size(),
                "invalid BLAS leaf range");
        for (auto const& triangle : triangles | std::views::drop(next_triangle) | std::views::take(count)) {
            require(triangle.source_triangle < seen.size() && !seen[triangle.source_triangle], "invalid or repeated source triangle");
            seen[triangle.source_triangle] = true;
            require(contains(triangle.a) && contains(triangle.b) && contains(triangle.c), "leaf misses a triangle vertex");
        }
        next_triangle += count;
    };
    visit(visit, 0U);
    require(next_node == nodes.size() && next_triangle == triangles.size(), "unreachable nodes or triangles");
}

XMVECTOR world_vertex(const WorldFixture& world, std::size_t index) {
    const auto& position = world.mesh->vertices[world.mesh->indices[index]].position;
    return XMVector3Transform(XMLoadFloat3(&position), XMLoadFloat4x4(&world.transform));
}

float dot(XMVECTOR a, XMVECTOR b) { return XMVectorGetX(XMVector3Dot(a, b)); }

std::optional<RayHit> brute_force(std::span<const WorldFixture> worlds, const RayQuery& ray) {
    const auto            origin = XMLoadFloat3(&ray.origin);
    const auto            direction = XMLoadFloat3(&ray.direction);
    float                 maximum = ray.maximum;
    std::optional<RayHit> hit;
    for (std::uint32_t instance = 0; instance < worlds.size(); ++instance) {
        const auto& world = worlds[instance];
        for (std::size_t index = 0; index < world.mesh->indices.size(); index += 3) {
            const auto  a = world_vertex(world, index);
            const auto  edge_ab = world_vertex(world, index + 1) - a;
            const auto  edge_ac = world_vertex(world, index + 2) - a;
            const auto  normal = XMVector3Cross(edge_ab, edge_ac);
            const float denominator = dot(normal, direction);
            if (std::abs(denominator) < 1e-7f) {
                continue;
            }
            const auto distance = dot(normal, a - origin) / denominator;
            // Iteration is already in ascending instance and source triangle order.
            if (distance < ray.minimum || distance > maximum || (hit && distance == maximum)) {
                continue;
            }

            const auto  offset = origin + direction * distance - a;
            const float aa = dot(edge_ab, edge_ab);
            const float bb = dot(edge_ac, edge_ac);
            const float ab = dot(edge_ab, edge_ac);
            const float ax = dot(edge_ab, offset);
            const float bx = dot(edge_ac, offset);
            const float area_squared = aa * bb - ab * ab;
            const float u = (bb * ax - ab * bx) / area_squared;
            const float v = (aa * bx - ab * ax) / area_squared;
            if (u >= 0 && v >= 0 && u + v <= 1) {
                maximum = distance;
                hit = RayHit{instance, static_cast<std::uint32_t>(index / 3), distance, {u, v}};
            }
        }
    }
    return hit;
}

void compare_ray(const RayAcceleration& acceleration, std::span<const WorldFixture> worlds, const RayQuery& ray) {
    const auto expected = brute_force(worlds, ray);
    const auto hit = acceleration.trace_nearest(ray);
    require(bool(expected) == bool(hit) && bool(expected) == acceleration.trace_any(ray), "hit/miss disagrees with brute force");
    if (hit) {
        require(expected->instance == hit->instance && expected->triangle == acceleration.triangle(*hit).source_triangle &&
                    std::abs(expected->distance - hit->distance) < 0.0002f &&
                    std::abs(expected->barycentrics.x - hit->barycentrics.x) < 0.0002f &&
                    std::abs(expected->barycentrics.y - hit->barycentrics.y) < 0.0002f,
                "nearest hit triangle, world parameter or barycentrics disagree");
    }
}

void check_geometry(const RayAcceleration& acceleration, std::span<const WorldFixture> worlds) {
    for (const auto& world : worlds) {
        for (std::size_t index = 0; index < world.mesh->indices.size(); index += 3) {
            const auto a = world_vertex(world, index);
            const auto b = world_vertex(world, index + 1);
            const auto c = world_vertex(world, index + 2);
            const auto target = a * 0.31f + b * 0.27f + c * 0.42f;
            const auto normal = XMVector3Normalize(XMVector3Cross(b - a, c - a));
            RayQuery   ray{};
            XMStoreFloat3(&ray.origin, target + normal * 6);
            XMStoreFloat3(&ray.direction, normal * -2.5f);
            compare_ray(acceleration, worlds, ray);
            ray.maximum = 2.3f;
            compare_ray(acceleration, worlds, ray);
            ray.minimum = 2.5f;
            ray.maximum = 7.0f;
            compare_ray(acceleration, worlds, ray);
        }
    }
    SCOPED_TRACE("ray sample seed 442");
    std::mt19937                          random(442);
    std::uniform_real_distribution<float> position(-14, 14);
    std::uniform_real_distribution<float> slope(-1, 1);
    for (std::size_t index = 0; index < 500; ++index) {
        RayQuery ray{{position(random), position(random), -8}, {slope(random), slope(random), 2}};
        compare_ray(acceleration, worlds, ray);
    }
}

void run(RayBuildMethod method) {
    const auto first = make_mesh(8);
    const auto second = make_mesh(5);
    const auto first_blas = build_ray_blas(first.vertices, first.indices, {}, method);
    const auto second_blas = build_ray_blas(second.vertices, second.indices, {}, method);
    require(first_blas->nodes().size() > 1 && second_blas->nodes().size() > 1, "expected nontrivial BLASes");

    std::array inputs{RayInstanceInput{first_blas, store(XMMatrixTranslation(-6, 0, 1)), 10},
                      RayInstanceInput{first_blas,
                                       store(XMMatrixRotationY(0.43f) * XMMatrixScaling(-1.5f, 0.5f, 2.1f) * XMMatrixTranslation(6, 1, 3)),
                                       20},
                      RayInstanceInput{second_blas, store(XMMatrixRotationZ(-0.21f) * XMMatrixTranslation(0, 6, -1)), 30}};
    std::array worlds{WorldFixture{&first, inputs[0].local_to_world}, WorldFixture{&first, inputs[1].local_to_world},
                      WorldFixture{&second, inputs[2].local_to_world}};
    RayAcceleration acceleration;
    const auto      created = acceleration.set_instances(inputs);
    require(created.blas_changed && created.tlas_rebuilt && !created.tlas_refitted && created.instances_changed,
            "initial publication did not build both acceleration levels");
    require(acceleration.triangles().size() == 13 && acceleration.tlas_nodes().size() == 5 &&
                acceleration.blas_nodes().size() == first_blas->nodes().size() + second_blas->nodes().size(),
            "shared BLASes were copied per instance");
    require(acceleration.instances()[0].blas_root == acceleration.instances()[1].blas_root &&
                acceleration.instances()[2].blas_root == first_blas->nodes().size() && acceleration.instances()[1].orientation_sign == -1,
            "BLAS root offsets or mirrored orientation incorrect");
    require(acceleration.triangles().front().uv0_a.x == 0.1f && acceleration.triangles().front().uv1_a.x == 0.7f,
            "GPU triangle payload lost a UV set");
    check_geometry(acceleration, worlds);

    const std::array mesh_order{second_blas, first_blas};
    const auto       shared = std::make_shared<PackedRayGeometry const>(mesh_order);
    const auto       remapped = acceleration.set_instances(inputs, shared);
    require(remapped.blas_changed && remapped.instances_changed && !remapped.tlas_rebuilt && !remapped.tlas_refitted &&
                acceleration.instances().front().blas_root == second_blas->nodes().size() &&
                acceleration.blas_nodes().data() == shared->nodes().data(),
            "Binding a different packed mesh layout should remap placements without rebuilding the TLAS or packing the geometry again");
    check_geometry(acceleration, worlds);

    const auto* const             blas_address = acceleration.blas_nodes().data();
    const auto* const             atlas_address = acceleration.atlas();
    const std::vector<RayBvhNode> previous_tlas(acceleration.tlas_nodes().begin(), acceleration.tlas_nodes().end());
    inputs[0].local_to_world = worlds[0].transform = store(XMMatrixScaling(0.55f, 1.7f, 2.2f) * XMMatrixTranslation(-7, -5, 5));
    inputs[2].local_to_world = worlds[2].transform = store(XMMatrixRotationY(-0.37f) * XMMatrixTranslation(1, -6, 0));
    const auto edited = acceleration.set_instances(inputs);
    require(!edited.blas_changed && !edited.tlas_rebuilt && edited.tlas_refitted && edited.instances_changed &&
                acceleration.blas_nodes().data() == blas_address && acceleration.atlas() == atlas_address,
            "transform-only edits replaced packed BLAS backing or rebuilt the TLAS");
    require(std::ranges::equal(previous_tlas, acceleration.tlas_nodes(),
                               [](const RayBvhNode& a, const RayBvhNode& b) {
                                   return a.left_or_first == b.left_or_first && a.right_or_count == b.right_or_count;
                               }),
            "refit changed TLAS topology");
    require(acceleration.tlas_nodes().front().minimum.y < previous_tlas.front().minimum.y, "refit did not update the root bounds");
    check_geometry(acceleration, worlds);

    const auto unchanged = acceleration.set_instances(inputs);
    require(!unchanged.blas_changed && !unchanged.tlas_rebuilt && !unchanged.tlas_refitted && !unchanged.instances_changed,
            "identical inputs caused acceleration work");

    std::swap(inputs[0], inputs[2]);
    std::swap(worlds[0], worlds[2]);
    const auto reordered = acceleration.set_instances(inputs);
    require(!reordered.blas_changed && reordered.tlas_rebuilt && !reordered.tlas_refitted &&
                acceleration.blas_nodes().data() == blas_address,
            "reordering rebuilt shared BLAS backing");
    check_geometry(acceleration, worlds);

    auto invalid = inputs;
    invalid[1].local_to_world = store(XMMatrixScaling(0, 1, 1));
    bool rejected = false;
    try {
        acceleration.set_instances(invalid);
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    require(rejected && !acceleration.set_instances(inputs).instances_changed, "invalid instance transform changed acceleration state");

    const auto removed = acceleration.set_instances(std::span(inputs).subspan(1));
    require(removed.blas_changed && removed.tlas_rebuilt && acceleration.triangles().size() == 8,
            "unused BLAS was not removed from the packed stream");
    check_geometry(acceleration, std::span(worlds).subspan(1));
    auto const cleared = acceleration.set_instances({});
    EXPECT_TRUE(cleared.instances_changed);
    EXPECT_FALSE(cleared.tlas_rebuilt);
    EXPECT_FALSE(cleared.tlas_refitted);
    require(acceleration.instances().empty() && acceleration.tlas_nodes().empty() && acceleration.blas_nodes().empty(),
            "empty publication retained stale GPU data");
}

} // namespace

TEST(SceneRayAcceleration, BoundsAndRayQueries) {
    for (auto const method : methods) {
        SCOPED_TRACE(static_cast<int>(method));
        run(method);
    }
}

TEST(SceneRayAcceleration, EdgeTolerancePreservesFiniteEndpoints) {
    auto mesh = make_mesh(1);
    mesh.vertices[0].position = {0, 0, 0};
    mesh.vertices[1].position = {1, 0, 0};
    mesh.vertices[2].position = {0, 1, 0};
    RayAcceleration acceleration;
    acceleration.set_instances(std::array{RayInstanceInput{build_ray_blas(mesh.vertices, mesh.indices), store(XMMatrixIdentity())}});
    auto const check = [&](RayQuery const& ray, bool expected) {
        EXPECT_EQ(acceleration.trace_nearest(ray).has_value(), expected);
        EXPECT_EQ(acceleration.trace_any(ray), expected);
    };
    // The shader accepts a one-millionth barycentric error at each edge.
    // Both offsets fit inside the broad-phase margin, so the triangle decides.
    for (float const offset : {0.5e-6F, 1.5e-6F}) {
        SCOPED_TRACE(offset);
        bool const accepted = offset < 1.e-6F;
        check({{-offset, .5F, -1}, {0, 0, 1}, 1, 1}, accepted);
        check({{.5F, -offset, -1}, {0, 0, 1}, 1, 1}, accepted);
        check({{.5F, .5F + offset, -1}, {0, 0, 1}, 1, 1}, accepted);
    }
    check({{.5F, .5F, -1}, {0, 0, 1}, 0, std::nextafter(1.F, 0.F)}, false);
    check({{.5F, .5F, -1}, {0, 0, 1}, std::nextafter(1.F, 2.F), 2}, false);
}

TEST(SceneRayAcceleration, InteriorSlabsPreserveOctantsAndParallelAxes) {
    auto const      mesh = make_mesh(16);
    RayAcceleration acceleration;
    acceleration.set_instances(std::array{RayInstanceInput{build_ray_blas(mesh.vertices, mesh.indices), store(XMMatrixIdentity())}});
    ASSERT_GT(acceleration.blas_nodes().size(), 1U);
    for (float x : {-.25F, .25F, -0.F, 0.F, std::numeric_limits<float>::denorm_min()}) {
        for (float y : {-.125F, .125F}) {
            for (float z : {-1.F, 1.F}) {
                RayQuery   ray{{-2.75F - x, -.75F - y, -z}, {x, y, z}, 1.F, 1.F};
                auto const hit = acceleration.trace_nearest(ray);
                ASSERT_TRUE(hit);
                EXPECT_EQ(acceleration.triangle(*hit).source_triangle, 0U);
                EXPECT_TRUE(acceleration.trace_any(ray));
                ray.minimum = 0.F;
                ray.maximum = std::nextafter(1.F, 0.F);
                EXPECT_FALSE(acceleration.trace_any(ray));
            }
        }
    }
}

TEST(SceneRayAcceleration, BuildersChooseDistinctSpatialPartitions) {
    auto mesh = make_mesh(12);
    // The outlier dominates surface area on X. Three raised triangles share
    // the highest Morton bit on Z. A median divides the twelve evenly.
    for (unsigned i = 0U; i < 12U; ++i) {
        float const x = i == 11U ? 100.0F : 2.0F * static_cast<float>(i);
        float const z = i % 4U == 0U ? 1.0F : 0.0F;
        mesh.vertices[i * 3U].position = {x, 0, z};
        mesh.vertices[i * 3U + 1U].position = {x + 1, 0, z};
        mesh.vertices[i * 3U + 2U].position = {x, 1, z};
    }
    for (auto const method : methods) {
        SCOPED_TRACE(static_cast<int>(method));
        auto const blas = build_ray_blas(mesh.vertices, mesh.indices, {}, method);
        EXPECT_EQ(blas->build_method(), method);
        check_tree(*blas, 12U);
        auto const& right = blas->nodes()[blas->nodes().front().right_or_count];
        if (method == RayBuildMethod::Median) {
            EXPECT_EQ(right.right_or_count & ray_bvh_leaf_flag, 0U);
        } else {
            EXPECT_EQ(right.right_or_count, ray_bvh_leaf_flag | (method == RayBuildMethod::BinnedSah ? 1U : 3U));
        }
        auto const      transform = store(XMMatrixIdentity());
        RayAcceleration acceleration;
        acceleration.set_instances(std::array{RayInstanceInput{blas, transform}});
        check_geometry(acceleration, std::array{WorldFixture{&mesh, transform}});
    }
}

TEST(SceneRayAcceleration, CoincidentHitsPreferLowerInstanceThenSourceTriangle) {
    auto mesh = make_mesh(10);
    // The left subtrees are visited first and contain the higher IDs.
    for (unsigned i = 0U; i < 10U; ++i) {
        float const x = i < 5U ? 0.125F : -0.125F;
        mesh.vertices[i * 3U].position = {x - 1, -1, 0};
        mesh.vertices[i * 3U + 1U].position = {x + 1, -1, 0};
        mesh.vertices[i * 3U + 2U].position = {x, 1, 0};
    }
    RayQuery const ray{{0, 0, -1}, {0, 0, 1}, 1, 1};
    for (auto const method : methods) {
        SCOPED_TRACE(static_cast<int>(method));
        auto const       blas = build_ray_blas(mesh.vertices, mesh.indices, {}, method);
        std::array const inputs{RayInstanceInput{blas, store(XMMatrixTranslation(0.125F, 0, 0))},
                                RayInstanceInput{blas, store(XMMatrixTranslation(-0.125F, 0, 0)), 1, true, true}};
        RayAcceleration  acceleration;
        acceleration.set_instances(inputs);
        auto const hit = acceleration.trace_nearest(ray);
        ASSERT_TRUE(hit);
        EXPECT_EQ(hit->instance, 0U);
        EXPECT_EQ(acceleration.triangle(*hit).source_triangle, 0U);
        EXPECT_EQ(hit->distance, 1.0F);
        unsigned visited = 0U;
        EXPECT_FALSE(acceleration.trace_any(ray, [&](RayHit const&) {
            ++visited;
            return false;
        }));
        EXPECT_EQ(visited, 20U);
    }
}

TEST(SceneRayAcceleration, DeepAndCoincidentSplitsStayBoundedAndDeterministic) {
    auto       mesh = make_mesh(1024);
    auto const place = [&](unsigned i, XMFLOAT3 point) {
        for (unsigned corner = 0U; corner < 3U; ++corner) {
            mesh.vertices[i * 3U + corner].position = point;
        }
    };
    for (auto const method : methods) {
        SCOPED_TRACE(static_cast<int>(method));
        for (auto& vertex : mesh.vertices) {
            vertex.position = {};
        }
        if (method == RayBuildMethod::Morton) {
            // Peel off one key for each bit, then hundreds of equal keys remain.
            place(30U, {1024, 1024, 1024});
            for (unsigned bit = 0U; bit < 10U; ++bit) {
                float const value = static_cast<float>(1U << bit);
                place(3U * bit, {value, 0, 0});
                place(3U * bit + 1U, {0, value, 0});
                place(3U * bit + 2U, {0, 0, value});
            }
        } else {
            // Successive outliers occupy separate SAH bins, with a root wider
            // than the largest finite float. Every vertex itself is finite.
            for (unsigned i = 0U; i < 50U; ++i) {
                place(i, {std::ldexp(1.0F, static_cast<int>(i) * 5 - 120), 0, 0});
            }
            auto const limit = std::numeric_limits<float>::max();
            place(50U, {limit, 0, 0});
            place(51U, {-limit, 0, 0});
        }
        auto const first = build_ray_blas(mesh.vertices, mesh.indices, {}, method);
        auto const second = build_ray_blas(mesh.vertices, mesh.indices, {}, method);
        check_tree(*first, mesh.indices.size() / 3U);
        ASSERT_EQ(first->nodes().size(), second->nodes().size());
        EXPECT_EQ(std::memcmp(first->nodes().data(), second->nodes().data(), first->nodes().size_bytes()), 0);
        EXPECT_TRUE(std::ranges::equal(first->triangles(), second->triangles(), {}, &RayGeometryTriangle::source_triangle,
                                       &RayGeometryTriangle::source_triangle));
    }
}

TEST(SceneRayAcceleration, StaticAndPoseAtlasesResolveIndependentOffsets) {
    auto const       first = make_mesh(13);
    auto const       second = make_mesh(9);
    auto const       rest = build_ray_blas(first.vertices, first.indices);
    auto const       pose = build_ray_blas(second.vertices, second.indices);
    std::array       inputs{RayInstanceInput{rest, store(XMMatrixTranslation(-5, 0, 0)), 1},
                            RayInstanceInput{pose, store(XMMatrixTranslation(5, 0, 2)), 2, true, true}};
    std::array const worlds{WorldFixture{&first, inputs[0].local_to_world}, WorldFixture{&second, inputs[1].local_to_world}};
    RayAcceleration  acceleration;
    acceleration.set_instances(inputs);
    EXPECT_EQ(acceleration.instances()[0].blas_root, 0U);
    EXPECT_EQ(acceleration.instances()[1].blas_root, 0U);
    EXPECT_EQ(acceleration.triangles().size(), 13U);
    EXPECT_EQ(acceleration.triangles(true).size(), 9U);
    check_geometry(acceleration, worlds);
    auto const* static_nodes = acceleration.blas_nodes().data();
    inputs[1].blas = build_ray_blas(second.vertices, second.indices);
    acceleration.set_instances(inputs);
    EXPECT_EQ(static_nodes, acceleration.blas_nodes().data());
    check_geometry(acceleration, worlds);
    acceleration.set_instances(std::span(inputs).subspan(1));
    EXPECT_TRUE(acceleration.triangles().empty());
    check_geometry(acceleration, std::span(worlds).subspan(1));
    inputs[1].deformed = false;
    acceleration.set_instances(inputs);
    EXPECT_TRUE(acceleration.triangles(true).empty());
    check_geometry(acceleration, worlds);
}

namespace {
void check_refit(RayBuildMethod method) {
    auto fixture = make_mesh(17);
    auto previous = std::make_shared<tajs::assets::MeshAsset>();
    previous->vertices = fixture.vertices;
    previous->indices = fixture.indices;
    auto const original = build_ray_blas(previous->vertices, previous->indices, {}, method);
    auto       pose = *previous;
    pose.deformation_active = true;
    pose.previous_pose_valid = true;
    pose.previous_pose_source = previous;
    for (auto& vertex : pose.vertices) {
        pose.previous_positions.push_back(vertex.position);
        vertex.position.x = -vertex.position.x + .4F * vertex.position.y;
        vertex.position.z += 2.F;
        vertex.normal = {0, 0, -1};
        vertex.tangent = {1, 0, 0, -1};
        vertex.color = {.75F, .25F, .125F, .5F};
    }

    auto refitted = original->try_refit(pose);
    ASSERT_TRUE(refitted);
    EXPECT_EQ(refitted->build_method(), method);
    check_tree(*refitted, pose.indices.size() / 3U);
    EXPECT_EQ(refitted->refit_count(), 1U);
    EXPECT_EQ(original->refit_count(), 0U);
    EXPECT_LT(original->nodes().front().maximum.z, refitted->nodes().front().minimum.z);
    auto const rebuilt = build_ray_blas(pose.vertices, pose.indices, pose.previous_positions, method);
    ASSERT_EQ(refitted->triangles().size(), rebuilt->triangles().size());
    auto const rebuilt_triangles = rebuilt->triangles();
    for (auto const& triangle : refitted->triangles()) {
        auto const counterpart = std::ranges::find(rebuilt_triangles, triangle.source_triangle, &RayGeometryTriangle::source_triangle);
        ASSERT_NE(counterpart, rebuilt_triangles.end());
        auto const expected = *counterpart;
        EXPECT_EQ(std::memcmp(&triangle, &expected, sizeof(triangle)), 0);
    }
    auto const bind = fixture;
    fixture.vertices.assign(pose.vertices.begin(), pose.vertices.end());
    auto const       transform = store(XMMatrixScaling(-1, 2, .5F));
    auto const       other = make_mesh(5);
    auto const       stationary = build_ray_blas(other.vertices, other.indices, {}, method);
    std::array const worlds{WorldFixture{&fixture, transform}, WorldFixture{&other, store(XMMatrixTranslation(10, 0, 0))}};
    for (auto const& blas : {refitted, rebuilt}) {
        auto const owner = std::make_shared<RayAcceleration>();
        auto&      acceleration = *owner;
        std::array instances{RayInstanceInput{original, transform, 15U, true, true},
                             RayInstanceInput{stationary, worlds[1].transform, 16U, true, true}};
        ASSERT_TRUE(acceleration.set_instances(instances).tlas_rebuilt);
        // Reverse the pose atlas while replacing the first mesh. The stationary
        // instance needs a new BLAS root even when its TLAS leaf stays put.
        instances.front().blas = blas;
        auto const atlas = std::make_shared<PackedRayGeometry const>(std::array{stationary, blas});
        // Simulate cancellation after the CPU update, before GPU publication.
        // Rollback must restore the unchanged row's remapped root as well.
        auto const* old_atlas = acceleration.atlas(true);
        {
            RayAcceleration::Transaction pending(owner);
            auto const                   staged =
                acceleration.set_instances(instances, {}, atlas, tajs::scene::RayBuildSettings{}.instance_build, 0.F, &pending);
            EXPECT_EQ(staged.tlas_refitted, blas == refitted);
            EXPECT_EQ(staged.tlas_rebuilt, blas == rebuilt);
            check_geometry(acceleration, worlds);
        }
        EXPECT_EQ(acceleration.atlas(true), old_atlas);
        EXPECT_EQ(acceleration.instances()[0].blas_root, 0U);
        EXPECT_EQ(acceleration.instances()[1].blas_root, original->nodes().size());
        std::array const prior{WorldFixture{&bind, transform}, worlds[1]};
        check_geometry(acceleration, prior);
        RayAcceleration::Transaction retry(owner);
        auto const update = acceleration.set_instances(instances, {}, atlas, tajs::scene::RayBuildSettings{}.instance_build, 0.F, &retry);
        retry.commit();
        EXPECT_EQ(acceleration.instances()[0].blas_root, stationary->nodes().size());
        EXPECT_EQ(acceleration.instances()[1].blas_root, 0U);
        EXPECT_EQ(update.tlas_refitted, blas == refitted);
        EXPECT_EQ(update.tlas_rebuilt, blas == rebuilt);
        EXPECT_FALSE(acceleration.set_instances(instances).instances_changed);
        check_geometry(acceleration, worlds);
    }
    std::swap(pose.indices[0], pose.indices[1]);
    EXPECT_FALSE(original->try_refit(pose));
    std::swap(pose.indices[0], pose.indices[1]);
    for (unsigned generation = 1; generation < RayBlas::max_refits; ++generation) {
        refitted = refitted->try_refit(pose);
        ASSERT_TRUE(refitted);
    }
    EXPECT_FALSE(refitted->try_refit(pose));
}
} // namespace

TEST(SceneRayAcceleration, ImmutableDeformationRefitMatchesRebuild) {
    for (auto const method : methods) {
        SCOPED_TRACE(static_cast<int>(method));
        check_refit(method);
    }
}

TEST(SceneRayAcceleration, RefitAcceptsUniformScaleButRejectsSevereOverlap) {
    constexpr unsigned count = 128U;
    auto               mesh = make_mesh(count);
    for (unsigned i = 0U; i < count; ++i) {
        float const x = 2.0F * static_cast<float>(i);
        mesh.vertices[3U * i].position = {x, 0, 0};
        mesh.vertices[3U * i + 1U].position = {x + 1, 0, 0};
        mesh.vertices[3U * i + 2U].position = {x, 1, 0};
    }
    auto previous = std::make_shared<tajs::assets::MeshAsset>();
    previous->vertices = mesh.vertices;
    previous->indices = mesh.indices;
    auto pose = *previous;
    pose.deformation_active = true;
    pose.previous_pose_valid = true;
    pose.previous_pose_source = previous;
    for (auto& vertex : pose.vertices) {
        pose.previous_positions.push_back(vertex.position);
        vertex.position.x *= 16;
        vertex.position.y *= 16;
    }
    auto scattered = pose;
    // Interleave the two halves of the same strip. Old leaves now span
    // half the mesh each, despite an unchanged root and index stream.
    for (unsigned i = 0U; i < count; ++i) {
        auto const source = i / 2U + (i % 2U) * (count / 2U);
        std::copy_n(mesh.vertices.begin() + 3U * source, 3U, scattered.vertices.begin() + 3U * i);
    }
    for (auto const method : methods) {
        SCOPED_TRACE(static_cast<int>(method));
        auto const original = build_ray_blas(mesh.vertices, mesh.indices, {}, method);
        EXPECT_TRUE(original->try_refit(pose));
        EXPECT_FALSE(original->try_refit(scattered));
        auto const rebuilt = build_ray_blas(scattered.vertices, scattered.indices, scattered.previous_positions, method);
        check_tree(*rebuilt, count);
    }
}

TEST(SceneRayAcceleration, TlasBuilderSwitchRepartitionsOnlyInstances) {
    auto const                       mesh = make_mesh(1);
    auto const                       blas = build_ray_blas(mesh.vertices, mesh.indices);
    std::array<RayInstanceInput, 13> inputs{};
    // Keep an empty material row at the front. TLAS leaves must point to the
    // original instance slots, independent of the order used for construction.
    for (unsigned i = 0U; i < 12U; ++i) {
        float const x = i == 11U ? 100.0F : 2.0F * static_cast<float>(i);
        float const z = i % 4U == 0U ? 1.0F : 0.0F;
        inputs[i + 1U] = {blas, store(XMMatrixTranslation(x, 0, z)), i + 1U};
    }
    RayAcceleration acceleration;
    for (auto method : {RayBuildMethod::Median, RayBuildMethod::BinnedSah, RayBuildMethod::Morton, RayBuildMethod::Median}) {
        SCOPED_TRACE(static_cast<int>(method));
        auto const previous = acceleration.blas_nodes().data();
        auto const update = acceleration.set_instances(inputs, {}, {}, method, 1.F);
        EXPECT_TRUE(update.tlas_rebuilt);
        EXPECT_FALSE(update.quality_rebuilt);
        EXPECT_FALSE(update.tlas_refitted);
        if (previous) {
            EXPECT_FALSE(update.blas_changed);
            EXPECT_EQ(acceleration.blas_nodes().data(), previous);
        }
        auto const nodes = acceleration.tlas_nodes();
        ASSERT_EQ(nodes.size(), 23U);
        // The last subtree of a preorder binary tree with n leaves has 2n-1
        // nodes. SAH isolates the distant outlier, Morton the three elevated rows.
        auto const right_count = (nodes.size() - nodes.front().right_or_count + 1U) / 2U;
        EXPECT_EQ(right_count, method == RayBuildMethod::Median ? 6U : (method == RayBuildMethod::BinnedSah ? 1U : 3U));
        for (unsigned row = 1U; row < inputs.size(); ++row) {
            float const x = inputs[row].local_to_world._41 - 2.75F;
            auto const  hit = acceleration.trace_nearest({{x, -.75F, -2}, {0, 0, 1}});
            ASSERT_TRUE(hit);
            EXPECT_EQ(hit->instance, row);
        }
        EXPECT_FALSE(acceleration.set_instances(inputs, {}, {}, method, 1.F).instances_changed);
    }
    EXPECT_THROW(acceleration.set_instances(inputs, {}, {}, RayBuildMethod::Morton, .5F), std::invalid_argument);
    EXPECT_FALSE(acceleration.set_instances(inputs, {}, {}, RayBuildMethod::Median).instances_changed);
}

TEST(SceneRayAcceleration, SparseTlasQualityRebuildUsesLastFullBuild) {
    auto const                       mesh = make_mesh(1);
    auto const                       blas = build_ray_blas(mesh.vertices, mesh.indices);
    std::array<RayInstanceInput, 64> strip{};
    for (unsigned i = 0U; i < strip.size(); ++i) {
        strip[i] = {blas, store(XMMatrixTranslation(4.F * static_cast<float>(i), 0, 0)), i + 1U};
    }
    for (auto const method : methods) {
        SCOPED_TRACE(static_cast<int>(method));
        RayAcceleration acceleration;
        auto            inputs = strip;
        auto const      publish = [&](float ratio) { return acceleration.set_instances(inputs, {}, {}, method, ratio); };
        ASSERT_TRUE(publish(1.25F).tlas_rebuilt);
        auto const* atlas = acceleration.blas_nodes().data();
        // Alternate disjoint dirty paths. Reusing an old pending slot would
        // combine stale bounds with the new leaf or skip one of its ancestors.
        for (unsigned row : {1U, 48U, 12U, 55U, 1U}) {
            inputs[row].local_to_world._41 += .25F;
            auto const update = publish(1.25F);
            EXPECT_TRUE(update.tlas_refitted);
            EXPECT_FALSE(update.quality_rebuilt);
            auto const hit = acceleration.trace_nearest({{inputs[row].local_to_world._41 - 2.75F, -.75F, -2}, {0, 0, 1}});
            ASSERT_TRUE(hit);
            EXPECT_EQ(hit->instance, row);
        }
        // Swap only two placements. Both old paths now span most of the strip.
        std::swap(inputs[1].local_to_world, inputs[62].local_to_world);
        auto const disabled = publish(0.F);
        EXPECT_TRUE(disabled.tlas_refitted);
        EXPECT_FALSE(disabled.tlas_rebuilt);
        EXPECT_FALSE(disabled.quality_rebuilt);
        EXPECT_FALSE(publish(0.F).instances_changed);
        auto const enabled = publish(1.25F);
        EXPECT_TRUE(enabled.tlas_rebuilt);
        EXPECT_TRUE(enabled.quality_rebuilt);
        EXPECT_FALSE(enabled.tlas_refitted);
        EXPECT_FALSE(publish(1.F).instances_changed);
        std::swap(inputs[1].local_to_world, inputs[62].local_to_world);
        auto const direct = publish(1.25F);
        EXPECT_TRUE(direct.tlas_rebuilt);
        EXPECT_TRUE(direct.quality_rebuilt);
        EXPECT_FALSE(direct.tlas_refitted);
        EXPECT_FALSE(direct.blas_changed);
        EXPECT_EQ(acceleration.blas_nodes().data(), atlas);
        EXPECT_FALSE(publish(1.F).instances_changed);
        for (unsigned row = 0U; row < inputs.size(); ++row) {
            auto const hit = acceleration.trace_nearest({{inputs[row].local_to_world._41 - 2.75F, -.75F, -2}, {0, 0, 1}});
            ASSERT_TRUE(hit);
            EXPECT_EQ(hit->instance, row);
        }
        acceleration.set_instances({}, {}, {}, method, 1.F);
        EXPECT_FALSE(acceleration.set_instances({}, {}, {}, method, 1.F).instances_changed);
        EXPECT_TRUE(acceleration.tlas_nodes().empty());
    }
}
