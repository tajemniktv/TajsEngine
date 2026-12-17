#include "engine/scene/geometry_fixture.h"

#include <gtest/gtest.h>

#include <cmath>
#include <stdexcept>

namespace {
using namespace tajs::scene;
using namespace DirectX;

TEST(SceneGeometryFixtureCpu, MorphAndSkinUpdateBoundsAndCorrespondence) {
    for (auto name : std::array<std::string_view, 4>{"geo-rigid", "geo-morph", "geo-skin", "geo-deform"}) {
        SCOPED_TRACE(std::string(name));
        bool const  rigid = name == "geo-rigid";
        float const base = name == "geo-morph" ? 0.F : .25F;
        float const shear = name == "geo-morph" || name == "geo-deform" ? .5F : 0.F;
        auto        world = geometry_fixture(name);
        auto const& row = world.sections.front();
        EXPECT_FALSE(row.mesh->previous_pose_valid);
        for (auto const& [step, amplitude] :
             std::array{std::pair{16U, 1.F}, std::pair{32U, 0.F}, std::pair{48U, -1.F}, std::pair{64U, 0.F}}) {
            auto const previous = row.mesh;
            pose_geometry_fixture(world, step);
            EXPECT_EQ(row.mesh->deformation_active, !rigid);
            EXPECT_EQ(row.transform._41, rigid ? .25F * amplitude : 0.F);
            if (rigid) {
                EXPECT_EQ(row.mesh, previous);
                EXPECT_FALSE(row.mesh->previous_pose_valid);
                EXPECT_TRUE(row.mesh->previous_positions.empty());
            } else {
                EXPECT_TRUE(row.mesh->previous_pose_valid);
                EXPECT_EQ(row.mesh->previous_pose_source.lock(), previous);
                ASSERT_EQ(row.mesh->previous_positions.size(), row.mesh->vertices.size());
                for (std::size_t i = 0; i < row.mesh->vertices.size(); ++i) {
                    auto const& vertex = row.mesh->vertices[i];
                    EXPECT_EQ(vertex.position.x, 2.F * vertex.uv.x - 1.F + amplitude * (base + shear * vertex.uv.y));
                    EXPECT_TRUE(
                        XMVector3Equal(XMLoadFloat3(&row.mesh->previous_positions[i]), XMLoadFloat3(&previous->vertices[i].position)));
                }
            }
            EXPECT_EQ(row.bounds.min.x, -1.F + amplitude * (amplitude < 0 ? base + shear : base));
            EXPECT_EQ(row.bounds.max.x, 1.F + amplitude * (amplitude < 0 ? base : base + shear));
            EXPECT_TRUE(XMVector3Equal(XMLoadFloat3(&row.bounds.min), XMLoadFloat3(&world.bounds.min)));
            EXPECT_TRUE(XMVector3Equal(XMLoadFloat3(&row.bounds.max), XMLoadFloat3(&world.bounds.max)));
        }
    }
    auto cube = geometry_fixture("geo-cube");
    EXPECT_THROW(pose_geometry_fixture(cube, 1), std::invalid_argument);
}

TEST(SceneGeometryFixtureCpu, SharedMeshAndStablePlacements) {
    for (auto const name : geometry_fixture_names) {
        SCOPED_TRACE(std::string(name));
        auto const world = geometry_fixture(name);
        auto const repeat = geometry_fixture(name);
        ASSERT_FALSE(world.sections.empty());
        ASSERT_EQ(world.sections.size(), repeat.sections.size());
        EXPECT_TRUE(world.lights.empty());
        EXPECT_EQ(world.environment.strength, 0.F);
        for (std::size_t i = 0; i < world.sections.size(); ++i) {
            auto const& row = world.sections[i];
            EXPECT_EQ(row.id, i + 1U);
            EXPECT_EQ(row.surface_key(), repeat.sections[i].surface_key());
            EXPECT_FALSE(row.casts_shadows);
            EXPECT_EQ(row.mesh, world.sections.front().mesh);
            auto const placement = XMLoadFloat4x4(&row.transform);
            auto const second = XMLoadFloat4x4(&repeat.sections[i].transform);
            for (unsigned j = 0; j < 4; ++j)
                EXPECT_TRUE(XMVector4Equal(placement.r[j], second.r[j]));
            EXPECT_TRUE(XMVector3LessOrEqual(XMLoadFloat3(&world.bounds.min), XMLoadFloat3(&row.bounds.min)));
            EXPECT_TRUE(XMVector3LessOrEqual(XMLoadFloat3(&row.bounds.max), XMLoadFloat3(&world.bounds.max)));
        }
    }
}

TEST(SceneGeometryFixtureCpu, MaskOnlyAppliesToNearSheet) {
    auto const world = geometry_fixture("geo-masked");
    ASSERT_EQ(world.sections.size(), 2U);
    auto const& front = world.sections[0];
    auto const& rear = world.sections[1];
    EXPECT_LT(front.bounds.max.z, rear.bounds.min.z);
    EXPECT_EQ(front.material.alpha_cutoff, .5F);
    EXPECT_EQ(rear.material.alpha_cutoff, 0.F);
    ASSERT_EQ(front.mesh->vertices.size(), 10U);
    ASSERT_EQ(front.mesh->indices.size(), 24U);
    for (unsigned i = 0; i < 10; ++i) {
        auto const& vertex = front.mesh->vertices[i];
        EXPECT_EQ(vertex.position.x, .5F * float(i / 2) - 1.F);
        EXPECT_EQ(vertex.color.w, float((i / 2) % 2));
    }
}

TEST(SceneGeometryFixtureCpu, EnginePrimitiveAttributesAndWinding) {
    for (auto const name : {"geo-cube", "geo-sphere", "geo-relief"}) {
        auto const  world = geometry_fixture(name);
        auto const& row = world.sections.at(0);
        auto const& mesh = *row.mesh;
        bool const  cube = std::string_view(name) == "geo-cube";
        bool const  relief = std::string_view(name) == "geo-relief";
        EXPECT_EQ(row.authored_outward_normals, cube);
        ASSERT_EQ(mesh.indices.size(), cube ? 36U : relief ? 128U * 128U * 6U : 960U * 3U);
        for (auto const& v : mesh.vertices) {
            auto const normal = XMLoadFloat3(&v.normal);
            auto const tangent = XMLoadFloat4(&v.tangent);
            EXPECT_NEAR(XMVectorGetX(XMVector3Length(normal)), 1.F, 1.e-5F);
            EXPECT_NEAR(XMVectorGetX(XMVector3Length(tangent)), 1.F, 1.e-5F);
            EXPECT_NEAR(XMVectorGetX(XMVector3Dot(normal, tangent)), 0.F, 1.e-5F);
            if (relief) {
                EXPECT_LT(v.normal.z, 0.F);
                EXPECT_LE(std::abs(v.position.z), .08F);
            } else
                EXPECT_NEAR(XMVectorGetX(XMVector3Dot(normal, XMLoadFloat3(&v.position))), .5F, 1.e-5F);
            EXPECT_EQ(std::abs(v.tangent.w), 1.F);
            EXPECT_TRUE(v.uv.x >= 0 && v.uv.x <= 1 && v.uv.y >= 0 && v.uv.y <= 1);
        }
        for (std::size_t i = 0; i < mesh.indices.size(); i += 3) {
            auto const& v = mesh.vertices.at(mesh.indices[i]);
            auto const  a = XMLoadFloat3(&v.position);
            auto const  b = XMLoadFloat3(&mesh.vertices.at(mesh.indices[i + 1]).position);
            auto const  c = XMLoadFloat3(&mesh.vertices.at(mesh.indices[i + 2]).position);
            auto const  orientation = XMVectorGetX(XMVector3Dot(XMVector3Cross(b - a, c - a), XMLoadFloat3(&v.normal)));
            EXPECT_GT(cube ? -orientation : orientation, 0.F);
        }
    }
}

TEST(SceneGeometryFixtureCpu, WorkloadControls) {
    EXPECT_EQ(geometry_fixture("geo-grid", 37).sections.size(), 37U);
    EXPECT_EQ(geometry_fixture("geo-corridor", 9).sections.size(), 36U);
    auto const overlap = geometry_fixture("geo-overlap", 7);
    EXPECT_EQ(overlap.camera.projection_kind, CameraProjection::Orthographic);
    EXPECT_FLOAT_EQ(overlap.bounds.max.z, 6.05F);
    auto const pair = geometry_fixture("geo-mirrored");
    EXPECT_GT(XMVectorGetX(XMMatrixDeterminant(XMLoadFloat4x4(&pair.sections.at(0).transform))), 0.F);
    EXPECT_LT(XMVectorGetX(XMMatrixDeterminant(XMLoadFloat4x4(&pair.sections.at(1).transform))), 0.F);
    EXPECT_THROW((void)geometry_fixture("unknown"), std::invalid_argument);
    EXPECT_THROW((void)geometry_fixture("geo-cube", 2), std::invalid_argument);
    EXPECT_THROW((void)geometry_fixture("geo-corridor", 32769), std::invalid_argument);
}
} // namespace
