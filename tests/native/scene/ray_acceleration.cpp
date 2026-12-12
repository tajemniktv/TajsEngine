#include "tests/support/environment.h"
#include "engine/renderer/transport/ray_acceleration.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <random>
#include <stdexcept>

namespace {
using namespace DirectX;
using namespace tajs::renderer;
using tajs::assets::MeshVertex;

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
            if (distance < ray.minimum || distance > maximum) {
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
    std::mt19937                          random(442);
    std::uniform_real_distribution<float> position(-14, 14);
    std::uniform_real_distribution<float> slope(-1, 1);
    for (std::size_t index = 0; index < 500; ++index) {
        RayQuery ray{{position(random), position(random), -8}, {slope(random), slope(random), 2}};
        compare_ray(acceleration, worlds, ray);
    }
}

void run() {
    const auto first = make_mesh(8);
    const auto second = make_mesh(5);
    const auto first_blas = build_ray_blas(first.vertices, first.indices);
    const auto second_blas = build_ray_blas(second.vertices, second.indices);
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
    const auto* const             triangles_address = acceleration.triangles().data();
    const std::vector<RayBvhNode> previous_tlas(acceleration.tlas_nodes().begin(), acceleration.tlas_nodes().end());
    inputs[0].local_to_world = worlds[0].transform = store(XMMatrixScaling(0.55f, 1.7f, 2.2f) * XMMatrixTranslation(-7, -5, 5));
    inputs[2].local_to_world = worlds[2].transform = store(XMMatrixRotationY(-0.37f) * XMMatrixTranslation(1, -6, 0));
    const auto edited = acceleration.set_instances(inputs);
    require(!edited.blas_changed && !edited.tlas_rebuilt && edited.tlas_refitted && edited.instances_changed &&
                acceleration.blas_nodes().data() == blas_address && acceleration.triangles().data() == triangles_address,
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
    acceleration.set_instances({});
    require(acceleration.instances().empty() && acceleration.tlas_nodes().empty() && acceleration.blas_nodes().empty(),
            "empty publication retained stale GPU data");
}

} // namespace

TEST(SceneRayAcceleration, BoundsAndRayQueries) { run(); }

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

TEST(SceneRayAcceleration, ImmutableDeformationRefitMatchesRebuild) {
    auto fixture = make_mesh(17);
    auto previous = std::make_shared<tajs::assets::MeshAsset>();
    previous->vertices = fixture.vertices;
    previous->indices = fixture.indices;
    auto const original = build_ray_blas(previous->vertices, previous->indices);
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
    EXPECT_EQ(refitted->refit_count(), 1U);
    EXPECT_EQ(original->refit_count(), 0U);
    EXPECT_LT(original->nodes().front().maximum.z, refitted->nodes().front().minimum.z);
    auto const rebuilt = build_ray_blas(pose.vertices, pose.indices, pose.previous_positions);
    ASSERT_EQ(refitted->triangles().size(), rebuilt->triangles().size());
    for (auto const& triangle : refitted->triangles()) {
        auto const counterpart = std::ranges::find(rebuilt->triangles(), triangle.source_triangle, &RayGeometryTriangle::source_triangle);
        ASSERT_NE(counterpart, rebuilt->triangles().end());
        EXPECT_EQ(std::memcmp(&triangle, &*counterpart, sizeof(triangle)), 0);
    }
    fixture.vertices = pose.vertices;
    auto const       transform = store(XMMatrixScaling(-1, 2, .5F));
    std::array const worlds{WorldFixture{&fixture, transform}};
    for (auto const& blas : {refitted, rebuilt}) {
        RayAcceleration acceleration;
        std::array      instances{RayInstanceInput{original, transform, 15U}};
        ASSERT_TRUE(acceleration.set_instances(instances).tlas_rebuilt);
        instances.front().blas = blas;
        auto const update = acceleration.set_instances(instances);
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
