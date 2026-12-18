#include "engine/scene/geometry_fixture.h"
#include "engine/assets/primitive_mesh.h"
#include "engine/renderer/frame/frame_plan.h"

#include <gtest/gtest.h>

#include <cmath>
#include <stdexcept>
#include <string>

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

TEST(SceneGeometryFixtureCpu, EnginePrimitiveControlsFaceCameraAndFitSquareView) {
    using namespace tajs::assets;
    for (auto const& descriptor : primitive_descriptors) {
        std::string const name = descriptor.kind == PrimitiveKind::Box ? "geo-cube" : "geo-" + std::string(descriptor.key);
        SCOPED_TRACE(name);
        auto const world = geometry_fixture(name);
        ASSERT_EQ(world.sections.size(), 1U);
        auto const& row = world.sections.front();
        ASSERT_EQ(row.mesh, primitive_mesh(descriptor.kind));
        EXPECT_EQ(row.authored_outward_normals, descriptor.authored_outward_normals);
        auto const transform = XMLoadFloat4x4(&row.transform);
        auto const camera = XMLoadFloat3(&world.camera.position);
        auto const slope = std::tan(XMConvertToRadians(world.camera.vertical_fov_degrees) * .5F);
        for (auto const& vertex : row.mesh->vertices) {
            auto const delta = XMVectorSubtract(XMVector3TransformCoord(XMLoadFloat3(&vertex.position), transform), camera);
            auto const extent = XMVectorGetZ(delta) * slope;
            EXPECT_LT(std::abs(XMVectorGetX(delta)), extent);
            EXPECT_LT(std::abs(XMVectorGetY(delta)), extent);
            if (descriptor.kind == PrimitiveKind::Plane) {
                auto const normal = XMVector3TransformNormal(XMLoadFloat3(&vertex.normal), transform);
                EXPECT_NEAR(XMVectorGetZ(normal), -1.F, 1.e-6F);
            }
        }
        EXPECT_GT(row.bounds.max.x - row.bounds.min.x, .9F);
        EXPECT_GT(row.bounds.max.y - row.bounds.min.y, .9F);
        EXPECT_THROW((void)geometry_fixture(name, 2), std::invalid_argument);
    }
}

TEST(SceneGeometryFixtureCpu, GeometryOnlyInputsAndPasses) {
    using namespace tajs::renderer;
    for (auto name : geometry_fixture_names) {
        SCOPED_TRACE(std::string(name));
        auto const world = geometry_fixture(name);
        EXPECT_FALSE(world.environment.sky || world.environment.celestial || world.environment.image_based || world.environment.encoded);
        EXPECT_EQ(world.environment.atmosphere.aerial_strength, 0.F);
        FrameAvailability availability{};
        availability.has_instances = !world.sections.empty();
        availability.perspective_camera = world.camera.projection_kind == CameraProjection::Perspective;
        for (auto const& row : world.sections) {
            ASSERT_TRUE(row.mesh);
            EXPECT_EQ(row.mesh->topology, tajs::assets::MeshTopology::Triangles);
            EXPECT_TRUE(row.readers.camera && row.readers.rays);
            auto const& material = row.material;
            EXPECT_TRUE(XMVector3Equal(XMLoadFloat3(&material.emission), XMVectorZero()));
            EXPECT_EQ(material.transmission, 0.F);
            EXPECT_EQ(material.diffuse_transmission, 0.F);
            EXPECT_FALSE(material.emissive_texture.image || material.normal_texture.image || material.metallic_roughness_texture.image ||
                         material.occlusion_texture.image);
            EXPECT_EQ(bool(material.base_color_texture.image), name == "geo-cutout" && row.id == 1);
            EXPECT_EQ(material.alpha_cutoff, (name == "geo-cutout" || name == "geo-masked") && row.id == 1 ? .5F : 0.F);
        }
        auto const check = [&](Output output) {
            SCOPED_TRACE(static_cast<unsigned>(output));
            auto const frame = geometry_fixture_options(output);
            EXPECT_EQ(frame.contribution_mask(), 0xff03U);
            EXPECT_FALSE(frame.ambient_occlusion || frame.path_transport || frame.mesh_light_sampling || frame.gpu_shadow_culling);
            auto const publication = frame_publication(frame);
            EXPECT_FALSE(publication.ray_scene || publication.directional_casters || publication.local_casters);
            auto const plan = make_frame_plan(frame, availability);
            ASSERT_TRUE(plan.available());
            for (unsigned index = 0; index < static_cast<unsigned>(Stage::Count); ++index) {
                auto const stage = static_cast<Stage>(index);
                if (stage != Stage::Culling && stage != Stage::DepthPrepass && stage != Stage::Surface && stage != Stage::Materials &&
                    stage != Stage::Preview)
                    EXPECT_FALSE(plan.executes(stage)) << stages[index].key;
            }
        };
        check(Output::Depth);
        check(Output::SurfaceId);
        check(Output::MotionVectors);
        for (auto output : geometry_shortcuts)
            check(output);
    }
    for (auto output : {Output::Lighting, Output::ShadowMap, Output::Occlusion, Output::DirectDiffuse, Output::PathReference,
                        Output::RayHitDistance, Output::TraceType, Output::FinalHdr})
        EXPECT_THROW((void)geometry_fixture_options(output), std::invalid_argument);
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
            EXPECT_GT(orientation, 0.F);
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
