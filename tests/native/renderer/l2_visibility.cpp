#include "tests/support/primary_cases.h"
#include "tests/support/graphics.h"
#include "tests/support/l3_probe.h"
#include <iostream>
#include "tests/support/render_fixture.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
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
// from signed subareas on the dominant projection plane. Forming a Gram
// determinant can cancel to zero on thin triangles with a valid normal.
std::optional<Hit> intersect(Triangle const& triangle, Point ray) {
    auto   a = triangle[0], e = triangle[1] - a, f = triangle[2] - a;
    auto   normal = cross(e, f);
    double divisor = dot(normal, ray);
    if (divisor == 0 || !std::isfinite(divisor))
        return {};
    double t = dot(normal, a) / divisor;
    if (!std::isfinite(t) || t < .5 || t >= 8)
        return {};
    auto const   components = [](Point p) { return std::array{p.x, p.y, p.z}; };
    auto const   areas = components(normal);
    auto const   largest = std::ranges::max_element(areas, {}, [](double value) { return std::abs(value); });
    auto const   axis = static_cast<std::size_t>(largest - areas.begin());
    auto const   p = ray * t - a;
    double const u = components(cross(p, f))[axis] / *largest;
    double const v = components(cross(e, p))[axis] / *largest;
    if (!std::isfinite(u) || !std::isfinite(v) || u < 0 || v < 0 || u + v > 1)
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

TEST(RendererL0Intersection, SliverAndNonfiniteControls) {
    constexpr double width = 0x1p-27;
    Triangle const   sliver{{{0, 0, 2}, {1, 0, 2}, {1, width, 2}}};
    auto const       hit = intersect(sliver, {.25, width / 8, 1});
    ASSERT_TRUE(hit);
    EXPECT_EQ(hit->z, 2);
    EXPECT_EQ(hit->u, .25);
    EXPECT_EQ(hit->v, .25);
    EXPECT_FALSE(intersect(sliver, {.25, width / 2, 1}));
    EXPECT_FALSE(intersect(sliver, {1, 0, 0}));
    EXPECT_FALSE(intersect(sliver, {.25, 0, std::numeric_limits<double>::quiet_NaN()}));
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
TEST(RendererL2VisibilityGpu, CameraFootprintAgainstIndependentRays) {
    // World-space ray/plane intersection and Gram inverse. Do not clip
    // helper lanes to the triangle: a neighboring surface can have unrelated UVs.
    auto const samples = test::l3_probe("CameraFootprintProbe", 8 * 32 * 32 * 4);
    for (unsigned mode = 0; mode < 6; ++mode) {
        SCOPED_TRACE(mode);
        Triangle t{{{-1.5, -1.25, 2}, {1.75, -1, 3}, {.25, 1.5, 1.75}}};
        if (mode == 1)
            t[0] = {-.1875, -.125, .125};
        if (mode == 2)
            t[0].z = -.5;
        if (mode == 3)
            t[2] = {.625, 1.375, 2.375};
        if (mode == 5)
            t[1] = t[0];
        auto const   e = t[1] - t[0], f = t[2] - t[0], n = cross(e, f);
        double const ee = dot(e, e), ef = dot(e, f), ff = dot(f, f), determinant = ee * ff - ef * ef;
        auto const   plane = [&](double x, double y) {
            double const u = x / 16 - 1, v = 1 - y / 16;
            Point const  origin = mode == 4 ? Point{u, v, 0} : Point{};
            Point const  ray = mode == 4 ? Point{0, 0, 1} : Point{u, v, 1};
            double const z = dot(n, t[0] - origin) / dot(n, ray);
            Point const  local = ray * z - (t[0] - origin);
            return Hit{z, (ff * dot(local, e) - ef * dot(local, f)) / determinant, (ee * dot(local, f) - ef * dot(local, e)) / determinant};
        };
        auto const inside = [](Hit h) { return h.u >= 0 && h.v >= 0 && h.u + h.v <= 1 && h.z >= .5 && h.z <= 8; };
        unsigned   checked = 0, crossings = 0, clipped = 0;
        double     worst = 0;
        for (unsigned y = 0; y < 32; ++y)
            for (unsigned x = 0; x < 32; ++x) {
                unsigned const base = ((mode * 32 + y) * 32 + x) * 4;
                auto const&    center = samples.at(base);
                if (mode == 5) {
                    ASSERT_EQ(center[3], 0.F);
                    continue;
                }
                auto const h = plane(x + .5, y + .5);
                if (!inside(h)) {
                    if (h.z > 0 && h.z < .5 && h.u >= 0 && h.v >= 0 && h.u + h.v <= 1) {
                        ASSERT_EQ(center[3], 1.F);
                        EXPECT_LT(samples.at(base + 3)[3], 0.F);
                        ++clipped;
                    }
                    continue;
                }
                ++checked;
                ASSERT_EQ(center[3], 1.F);
                auto const  corner = plane(x + 1., y);
                auto const& actual = samples.at(base + 2);
                ASSERT_EQ(actual[3], 1.F);
                auto const check = [&](double value, double expected) {
                    EXPECT_NEAR(value, expected, 2e-5) << x << "," << y;
                    worst = std::max(worst, std::abs(value - expected));
                };
                check(center[0], 1 - h.u - h.v);
                check(center[1], h.u);
                check(center[2], h.v);
                check(actual[0], 1 - corner.u - corner.v);
                check(actual[1], corner.u);
                check(actual[2], corner.v);
                auto const hx = plane((x ^ 1U) + .5, y + .5), hy = plane(x + .5, (y ^ 1U) + .5);
                if (!inside(hx) || !inside(hy) || !inside(corner))
                    ++crossings;
                auto const&  uv = samples.at(base + 1);
                double const sx = x % 2 ? -1. : 1., sy = y % 2 ? -1. : 1.;
                check(uv[0], 8 * sx * (hx.v - h.v));
                check(uv[1], .125 * sx * (hx.u - h.u));
                check(uv[2], 8 * sy * (hy.v - h.v));
                check(uv[3], .125 * sy * (hy.u - h.u));
                auto const&  surface = samples.at(base + 3);
                double const len = std::hypot(h.u, h.v, 1.);
                check(surface[0], h.u / len);
                check(surface[1], h.v / len);
                check(surface[2], 1 / len);
                check(surface[3], (h.z - .5) / 7.5 * (mode == 4 ? 1. : 8 / h.z));
            }
        if (mode == 5)
            continue;
        EXPECT_GT(checked, 50U);
        EXPECT_GT(crossings, 0U);
        if (mode == 1)
            EXPECT_GT(clipped, 0U);
        std::cout << "Footprint case=" << mode << " checked=" << checked << " edge=" << crossings << " clipped=" << clipped
                  << " worst=" << worst << '\n';
    }

    for (unsigned lane = 0; lane < 2; ++lane) {
        SCOPED_TRACE(lane);
        auto const  base = (((6 + lane) * 32 + 16) * 32 + 16 + lane) * 4;
        auto const& center = samples.at(base);
        ASSERT_EQ(center[3], 1.F);
        EXPECT_NEAR(center[0], 19. / 48, 2e-5);
        EXPECT_NEAR(center[1], 13. / 48, 2e-5);
        EXPECT_NEAR(center[2], 1. / 3, 2e-5);
        // On the two valid centers z=2 and world y=-1/16. The exact
        // center derivatives are dz/dx=+/-2 and dz/dy=0 in pixel units.
        double const direction = lane == 0 ? 1. : -1.;
        auto const&  gradient = samples.at(base + 1);
        EXPECT_NEAR(gradient[0], direction * 16. / 3, 2e-5);
        EXPECT_NEAR(gradient[1], -direction * 19. / 384, 2e-5);
        EXPECT_NEAR(gradient[2], 0., 2e-5);
        EXPECT_NEAR(gradient[3], -1. / 64, 2e-5);
    }
}

TEST(RendererL2VisibilityGpu, ParallelHelperPreservesVisibleCenter) {
    graphics::Device   device(test::validation());
    Renderer           viewer(device, test::shader_assets());
    constexpr unsigned size = 32, pixel = 16 * size + 16;
    viewer.resize(size, size);

    auto world = test::world();
    world.lights.clear();
    auto& camera = world.camera;
    camera.position = {};
    camera.pitch = camera.yaw = camera.roll = camera.aspect_ratio = 0;
    camera.vertical_fov_degrees = 90;
    camera.near_distance_m = .5F;
    camera.far_distance_m = 8;

    // At (16.5, 16.5) the ray reaches the triangle at z=2. The
    // horizontal helper ray is parallel to its plane x - 3z/32 = -1/8.
    auto mesh = std::make_shared<assets::MeshAsset>();
    mesh->min = {-.03125F, -.5F, 1};
    mesh->max = {.25F, .5F, 4};
    mesh->vertices = {
        {.position = {-.03125F, -.5F, 1}, .normal = {0, 0, -1}, .uv = {0, 0}},
        {.position = {-.03125F, .5F, 1}, .normal = {0, 0, -1}, .uv = {1, 0}},
        {.position = {.25F, 0, 4}, .normal = {0, 0, -1}, .uv = {0, 1}},
    };
    mesh->indices = {0, 1, 2};
    auto& section = world.sections.emplace_back(test::section(1));
    section.mesh = mesh;
    section.material.double_sided = true;
    section.material.unlit = true;
    constexpr std::array color{.125F, .5F, .75F};
    section.material.base_color = {color[0], color[1], color[2]};
    test::publish(viewer, world, false);

    auto frame = geometry_fixture_options(Output::SurfaceId);
    test::visibility_buffer.apply(frame);
    viewer.draw(camera, frame);
    ASSERT_TRUE(viewer.frame_plan().available());
    ASSERT_TRUE(test::visibility_buffer.matches(viewer.frame_plan()));
    auto const identity = viewer.capture_linear(Output::SurfaceId);
    ASSERT_EQ(identity.pixels.at(4 * pixel), 1.F);
    ASSERT_EQ(identity.pixels.at(4 * (pixel + 1)), 0.F);
    EXPECT_NEAR(viewer.capture_linear(Output::Depth).pixels.at(4 * pixel), .8, 1e-6);

    frame.output = Output::BaseColor;
    viewer.draw(camera, frame);
    ASSERT_TRUE(viewer.frame_plan().available());
    ASSERT_TRUE(test::visibility_buffer.matches(viewer.frame_plan()));
    auto const base_color = viewer.capture_linear(Output::BaseColor);
    for (unsigned c = 0; c < color.size(); ++c) {
        EXPECT_NEAR(base_color.pixels.at(4 * pixel + c), color[c], 1e-6);
    }
}

TEST(RendererL2VisibilityGpu, SeparateInstances) { verify_visibility(Fixture::Separate); }
TEST(RendererL2VisibilityGpu, SingleMesh) { verify_visibility(Fixture::Grouped); }
TEST(RendererL2VisibilityGpu, InteriorNodes) { verify_visibility(Fixture::Dense); }
TEST(RendererL2VisibilityGpu, MirroredMotion) { verify_visibility(Fixture::Mirrored); }
TEST(RendererL2VisibilityGpu, DeformedVertices) { verify_visibility(Fixture::Deformed); }
} // namespace
