#include "tests/support/primary_cases.h"
#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <vector>

namespace {
using namespace tajs;
using namespace renderer;

struct Point {
    double x, y, z;
    Point operator-(Point b) const { return {x - b.x, y - b.y, z - b.z}; }
    Point operator*(double t) const { return {x * t, y * t, z * t}; }
};
double dot(Point a, Point b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Point cross(Point a, Point b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
using Triangle = std::array<Point, 3>;
struct Hit {
    double z, u, v;
};

// Camera at the origin. Solve the plane first, then recover barycentrics
// from the Gram matrix. No engine projection, mesh or BVH helpers.
std::optional<Hit> intersect(Triangle const& triangle, Point ray) {
    auto   a = triangle[0], e = triangle[1] - a, f = triangle[2] - a;
    auto   normal = cross(e, f);
    double divisor = dot(normal, ray);
    if (divisor == 0)
        return {};
    double t = dot(normal, a) / divisor;
    if (t < .5 || t >= 8)
        return {};
    auto   p = ray * t - a;
    double ee = dot(e, e), ef = dot(e, f), ff = dot(f, f);
    double determinant = ee * ff - ef * ef;
    double u = (ff * dot(p, e) - ef * dot(p, f)) / determinant;
    double v = (ee * dot(p, f) - ef * dot(p, e)) / determinant;
    if (u < 0 || v < 0 || u + v > 1)
        return {};
    return Hit{t, u, v};
}

TEST(RendererL0Intersection, PlaneAndAreaControls) {
    const Triangle tri{{{0, 0, 2}, {2, 0, 4}, {0, 2, 2}}};
    auto           h = intersect(tri, {.2, .2, 1});
    ASSERT_TRUE(h);
    EXPECT_NEAR(h->z, 2.5, 1e-14);
    EXPECT_NEAR(h->u, .25, 1e-14);
    EXPECT_NEAR(h->v, .25, 1e-14);
    EXPECT_TRUE(intersect(tri, {0, 0, 1}));
    EXPECT_FALSE(intersect(tri, {1, 0, 1}));
    EXPECT_FALSE(intersect(tri, {.45, .45, 1}));
    EXPECT_FALSE(intersect(tri, {2, 0, 1}));
    EXPECT_FALSE(intersect(Triangle{{tri[0], tri[0], tri[2]}}, {0, 0, 1}));
}

constexpr unsigned side = 64;
constexpr Point at(double x, double y, double z) { return {(x - 32) * z / 32, (32 - y) * z / 32, z}; }
constexpr std::array base_triangles{Triangle{at(4, 4, 6), at(60, 4, 6), at(60, 60, 6)}, Triangle{at(4, 4, 6), at(60, 60, 6), at(4, 60, 6)},
                                    Triangle{at(10, 12, 2), at(50, 12, 4), at(10, 32, 3)},
                                    Triangle{at(0, 0, .125), at(64, 0, .125), at(0, 64, .125)},
                                    Triangle{at(64, 64, 10), at(0, 64, 10), at(64, 0, 10)}};

enum class Fixture { Separate, Grouped, Dense, Mirrored, Deformed };
void verify_visibility(Fixture fixture) {
    bool const            dense = fixture == Fixture::Dense;
    bool const            grouped = dense || fixture == Fixture::Grouped;
    bool const            animate = fixture == Fixture::Mirrored;
    bool const            deform = fixture == Fixture::Deformed;
    std::vector<Triangle> triangles(base_triangles.begin(), base_triangles.end());
    // Deeper, fully occluded surfaces exercise interior nodes without changing the expected front layer.
    if (dense) {
        for (unsigned j = 1; j <= 32; ++j) {
            double z = 6 + j / 32.;
            triangles.push_back({at(8, 8, z), at(56, 8, z), at(8, 56, z)});
        }
    }
    graphics::Device device(test::validation());
    auto             world = test::world();
    world.lights.clear();
    world.sections.clear();
    auto& camera = world.camera;
    camera.position = {};
    camera.pitch = camera.yaw = camera.roll = camera.aspect_ratio = 0;
    camera.vertical_fov_degrees = 90;
    camera.near_distance_m = .5F;
    camera.far_distance_m = 8;
    std::shared_ptr<assets::MeshAsset> mesh;
    for (auto const& tri : triangles) {
        if (!grouped || !mesh) {
            mesh = std::make_shared<assets::MeshAsset>();
            mesh->min = {10, 10, 10};
            mesh->max = {-10, -10, -10};
            auto& row = world.sections.emplace_back(test::section(world.sections.size() + 1));
            row.mesh = mesh;
            row.material.double_sided = true;
        }
        for (unsigned j = 0; j < 3; j++) {
            auto p = tri[j];
            if (animate && world.sections.size() == 3) {
                // Inverse of a reflected, nonuniform axis swap and translation.
                auto& m = world.sections.back().transform;
                m._11 = m._22 = 0;
                m._12 = .5F;
                m._21 = 2;
                m._41 = .25F;
                p = {2 * p.y, (p.x - .25) / 2, p.z};
            }
            mesh->min = {std::min(mesh->min.x, float(p.x)), std::min(mesh->min.y, float(p.y)), std::min(mesh->min.z, float(p.z))};
            mesh->max = {std::max(mesh->max.x, float(p.x)), std::max(mesh->max.y, float(p.y)), std::max(mesh->max.z, float(p.z))};
            mesh->indices.push_back(static_cast<unsigned>(mesh->vertices.size()));
            mesh->vertices.push_back({.position = {float(p.x), float(p.y), float(p.z)},
                                      .normal = {0, 0, -1},
                                      .uv = {float(j == 1), float(j == 2)},
                                      .tangent = {1, 0, 0, -1}});
        }
    }
    auto const rest = world.sections.at(grouped ? 0 : 2).mesh;
    using Layout = scene::RayTraversalMethod;
    for (auto const provider : test::primary_cases)
        for (auto layout : {Layout::Binary, Layout::Stackless, Layout::Wide4, Layout::Compressed8})
            for (bool gpu : {false, true}) {
                if (gpu && (provider.primary_visibility == scene::PrimaryVisibility::Raster || !scene::supports_gpu_build(layout)))
                    continue;
                SCOPED_TRACE(gpu);
                if (provider.primary_visibility == scene::PrimaryVisibility::Raster && layout != Layout::Binary)
                    continue;
                SCOPED_TRACE(provider.label);
                SCOPED_TRACE(int(layout));
                auto frame = geometry_fixture_options(Output::TriangleIdentity);
                provider.apply(frame);
                frame.gpu_frustum_culling = false;
                frame.ray_build.traversal = layout;
                frame.ray_build.gpu_binary = gpu;
                Renderer viewer(device, test::shader_assets(), {}, RendererLifetime::WaitForIdle, frame.ray_geometry_mode, frame.ray_build);
                viewer.resize(side, side);
                std::shared_ptr<assets::MeshAsset const> previous;
                for (unsigned step = 0; step < (animate || deform ? 3U : 1U); ++step) {
                    SCOPED_TRACE(step);
                    if (animate) {
                        double shift = step == 1 ? .3125 : 0.;
                        world.sections.at(2).transform._41 = float(.25 + shift);
                        triangles[2] = base_triangles[2];
                        for (auto& v : triangles[2])
                            v.x += shift;
                    }
                    if (deform) {
                        auto pose = std::make_shared<assets::MeshAsset>(*rest);
                        pose->deformation_active = true;
                        pose->previous_pose_valid = previous != nullptr;
                        pose->previous_pose_source = previous;
                        if (previous)
                            for (auto const& v : previous->vertices)
                                pose->previous_positions.push_back(v.position);
                        // Move only the right vertex six pixels left, then restore it.
                        pose->vertices[1].position.x = step == 1 ? 1.5F : 2.25F;
                        pose->max.x = pose->vertices[1].position.x;
                        triangles[2][1] = at(step == 1 ? 44 : 50, 12, 4);
                        world.sections[2].mesh = pose;
                        previous = pose;
                    }
                    const auto upload = test::publish(viewer, world, frame.software_primary());
                    // The five-triangle BLAS has insufficient node space for a compressed group.
                    bool const cpu_nodes = gpu && grouped && !dense && layout == Layout::Compressed8;
                    if (gpu && step == 0) {
                        EXPECT_EQ(upload.ray_gpu_dispatches > 0, !cpu_nodes);
                        EXPECT_EQ(upload.ray_gpu_fallback_meshes, unsigned(cpu_nodes));
                    }
                    auto capture = [&](Output output) {
                        frame.output = output;
                        viewer.draw(camera, frame);
                        const auto& plan = viewer.frame_plan();
                        SCOPED_TRACE(int(output));
                        EXPECT_TRUE(plan.available());
                        EXPECT_TRUE(provider.matches(plan));
                        if (cpu_nodes) {
                            EXPECT_EQ(plan.fallback_reasons(), std::vector{FrameFallback::CpuNodeBuild});
                        } else {
                            EXPECT_TRUE(plan.fallback_reasons().empty());
                        }
                        EXPECT_FALSE(plan.executes(Stage::Lighting));
                        EXPECT_FALSE(plan.executes(Stage::Shadow));
                        if (frame.software_primary()) {
                            EXPECT_EQ(plan.effective.ray_build.traversal, layout);
                            EXPECT_EQ(plan.effective.ray_build.gpu_binary, gpu && !cpu_nodes);
                        }
                        return viewer.capture_linear(output);
                    };
                    auto                    id = capture(Output::TriangleIdentity);
                    auto                    uv = capture(Output::Uv0);
                    auto                    pos = capture(Output::WorldPosition);
                    auto                    dist = capture(Output::RayHitDistance);
                    auto                    geometric = capture(Output::GeometricNormal);
                    std::array<unsigned, 4> count{};
                    for (unsigned y = 0; y < side; y++)
                        for (unsigned x = 0; x < side; x++) {
                            SCOPED_TRACE(y * side + x);
                            auto     ray = at(x + .5, y + .5, 1);
                            unsigned row = 0;
                            Hit      best{8, 0, 0};
                            auto     i = 4 * (y * side + x);
                            for (unsigned j = 0; j < triangles.size(); j++) {
                                auto hit = intersect(triangles[j], ray);
                                if (!hit || hit->z > best.z)
                                    continue;
                                // Either adjacent primitive can own an exact shared edge.
                                if (hit->z == best.z && (grouped ? id.pixels.at(i + 1) == float(row - 1) : id.pixels.at(i) == float(row)))
                                    continue;
                                best = *hit;
                                row = j + 1;
                            }
                            ASSERT_EQ(id.pixels.at(i), grouped && row ? 1.F : float(row));
                            ASSERT_LT(row, count.size());
                            ++count[row];
                            ASSERT_EQ(dist.pixels.at(i + 3), float(row != 0));
                            if (!row)
                                continue;
                            ASSERT_EQ(id.pixels.at(i + 1), grouped ? float(row - 1) : 0.F);
                            auto const& tri = triangles.at(row - 1);
                            auto        n = cross(tri[1] - tri[0], tri[2] - tri[0]);
                            n = n * (1. / std::sqrt(dot(n, n)));
                            ASSERT_NEAR(geometric.pixels.at(i), n.x, .001);
                            ASSERT_NEAR(geometric.pixels.at(i + 1), n.y, .001);
                            ASSERT_NEAR(geometric.pixels.at(i + 2), n.z, .001);
                            ASSERT_NEAR(uv.pixels.at(i), best.u, 2e-4);
                            ASSERT_NEAR(uv.pixels.at(i + 1), best.v, 2e-4);
                            ASSERT_NEAR(pos.pixels.at(i), ray.x * best.z, 2e-4);
                            ASSERT_NEAR(pos.pixels.at(i + 1), ray.y * best.z, 2e-4);
                            ASSERT_NEAR(pos.pixels.at(i + 2), best.z, 2e-4);
                            ASSERT_NEAR(dist.pixels.at(i), std::hypot(ray.x, ray.y, 1.) * best.z, 2e-4);
                        }
                    EXPECT_EQ(count[0], 960U);
                    if (step == 1) {
                        EXPECT_GT(count[3], 300U);
                        EXPECT_LT(count[3], 400U);
                    } else {
                        EXPECT_EQ(count[3], 400U);
                    }
                    EXPECT_GT(count[1], 1000U);
                    EXPECT_GT(count[2], 1000U);
                }
            }
}
TEST(RendererL2VisibilityGpu, SeparateInstances) { verify_visibility(Fixture::Separate); }
TEST(RendererL2VisibilityGpu, SingleMesh) { verify_visibility(Fixture::Grouped); }
TEST(RendererL2VisibilityGpu, InteriorNodes) { verify_visibility(Fixture::Dense); }
TEST(RendererL2VisibilityGpu, MirroredMotion) { verify_visibility(Fixture::Mirrored); }
TEST(RendererL2VisibilityGpu, DeformedVertices) { verify_visibility(Fixture::Deformed); }
} // namespace
