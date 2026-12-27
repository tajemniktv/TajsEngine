#include "tests/support/posed_chart.h"
#include "tests/support/gpu_gate.h"
#include "tests/support/graphics.h"
#include "tests/support/primary_cases.h"
#include "tests/support/render_fixture.h"
#include "engine/assets/canonical_mesh.h"
#include "engine/renderer/geometry/render_resources.h"
#include "engine/scene/geometry_fixture.h"

#include <array>
#include <cmath>
#include <span>

namespace {
using namespace tajs;
using namespace tajs::renderer;

using namespace tajs::test::chart;

void check_draw(Renderer& view, scene::Camera const& camera, FrameOptions const& frame, test::PrimaryCase provider) {
    view.draw(camera, frame);
    auto const& plan = view.frame_plan();
    ASSERT_TRUE(plan.available());
    ASSERT_TRUE(provider.matches(plan));
    EXPECT_EQ(plan.executes(Stage::DepthPrepass), !frame.software_primary());
}

void check_hits(Renderer& view, scene::RenderWorldSnapshot const& world, scene::EntityId chart, assets::CanonicalMesh const& mesh,
                std::span<Probe const> probes, test::PrimaryCase provider, bool check_chart, bool open_mask = false) {
    auto frame = geometry_fixture_options(Output::TriangleIdentity);
    frame.gpu_frustum_culling = false;
    frame.static_mesh_lod_error_pixels = 0.F;
    provider.apply(frame);
    view.set_capture_world(world, {&frame, 1});
    ASSERT_NO_FATAL_FAILURE(check_draw(view, world.camera, frame, provider));
    auto const ids = view.capture_surface_ids();
    auto const raster_hits = frame.software_primary() ? std::vector<Renderer::SourceHit>{} : view.capture_source_hits();
    auto const triangles = view.capture_linear(Output::TriangleIdentity);
    auto const depth = view.capture_linear(Output::Depth);
    for (auto const& probe : probes) {
        SCOPED_TRACE(probe.name);
        auto const pixel = probe.pixel();
        bool const covered = open_mask || probe.covered;
        EXPECT_EQ(ids.pixels.at(pixel), covered ? chart : 0);
        if (!frame.software_primary()) {
            auto const& hit = raster_hits.at(pixel);
            EXPECT_EQ(hit.entity, covered ? chart : 0);
            EXPECT_EQ(hit.triangle, covered ? probe.triangle : ~0U);
        }
        EXPECT_NEAR(depth.pixels.at(4 * pixel), covered ? (probe.z - camera_z - near_z) / (far_z - near_z) : 1.F, .00002F);
        EXPECT_EQ(triangles.pixels.at(4 * pixel), covered ? 1.F : 0.F);
        if (covered) {
            auto const triangle = triangles.pixels.at(4 * pixel + 1);
            ASSERT_EQ(triangle, static_cast<float>(probe.triangle));
            EXPECT_EQ(triangles.pixels.at(4 * pixel + 2), 0.F);
            auto const face = assets::canonical_triangle(mesh, 0, static_cast<unsigned>(triangle));
            EXPECT_EQ(face.face, probe.triangle);
            EXPECT_EQ(face.corners, (std::array{probe.triangle * 3U, probe.triangle * 3U + 2U, probe.triangle * 3U + 1U}));
        }
    }
    if (!check_chart) {
        return;
    }

    frame.output = Output::Tangent;
    ASSERT_NO_FATAL_FAILURE(check_draw(view, world.camera, frame, provider));
    auto const tangents = view.capture_linear(Output::Tangent);
    // Native normals point toward -Z. ABC has tangent +X and bitangent +Y,
    // while ACD has tangent +Y and bitangent +X.
    EXPECT_NEAR(tangents.pixels.at(4 * posed[0].pixel() + 3), -1.F, .002F);
    EXPECT_NEAR(tangents.pixels.at(4 * posed[1].pixel() + 3), 1.F, .002F);
}

constexpr scene::EntityId backing = 901;
constexpr float           backing_z = 1.25F;
using Rgb = std::array<float, 3>;
constexpr Rgb behind{.125F, .5F, 1.F};

scene::RenderWorldSnapshot with_backing(scene::RenderWorldSnapshot const& chart) {
    scene::RenderWorldSnapshot world;
    world.camera = chart.camera;
    world.environment.strength = 0;
    scene::EvaluatedLight light;
    light.entity = 903;
    light.kind = scene::LightKind::Point;
    light.position = {69 / 32.F, 0, -30 / 32.F};
    light.properties.intensity = 120.F;
    light.properties.shadows = true;
    world.lights.push_back(light);
    world.sections.push_back(chart.sections.at(0));
    auto plane = test::section(backing, assets::PrimitiveKind::Plane);
    plane.transform = {8, 0, 0, 0, 0, 0, -1, 0, 0, 4, 0, 0, 0, 0, backing_z, 1};
    plane.casts_shadows = false;
    plane.material.emission = {behind[0], behind[1], behind[2]};
    world.sections.push_back(plane);
    return world;
}

// From the source corners and the specified barycentrics, UV0 is
// (.875,.25) / (.875,.75), UV1 is (.671875,.40625) / (.59375,.796875).
// (1.0625-u,v-.125) maps the latter to (2,1) and (3,3) on the 7x5 mask.
bool covered_by_paint(Probe const& probe, unsigned hole) { return probe.covered && hole != 2 + probe.triangle; }

Rgb paint(unsigned column, unsigned row) {
    auto linear = [](unsigned code) { return std::pow((code / 255.F + .055F) / 1.055F, 2.4F); };
    return {linear(40 * column), linear(50 * row), linear(20)};
}

void check_rgb(platform::LinearImage const& image, Probe const& probe, Rgb const& expected) {
    for (unsigned c = 0; c < 3; ++c)
        EXPECT_NEAR(image.pixels.at(4 * probe.pixel() + c), expected[c], .003F) << probe.name << ", channel " << c;
}

void check_paint(Renderer& view, scene::RenderWorldSnapshot const& world, test::PrimaryCase provider, unsigned hole) {
    for (auto output : {Output::TriangleIdentity, Output::Uv0, Output::BaseColor, Output::Emission, Output::Normals}) {
        SCOPED_TRACE(static_cast<int>(output));
        FrameOptions frame{.technique = Technique::Off, .output = output, .ambient_occlusion = false};
        provider.apply(frame);
        ASSERT_NO_FATAL_FAILURE(check_draw(view, world.camera, frame, provider));
        auto const image = view.capture_linear(output);
        if (output == Output::TriangleIdentity) {
            auto const ids = view.capture_surface_ids();
            auto const depth = view.capture_linear(Output::Depth);
            for (auto const& probe : posed) {
                bool const covered = covered_by_paint(probe, hole);
                EXPECT_EQ(ids.pixels.at(probe.pixel()), covered ? world.sections.front().id : backing) << probe.name;
                auto const z = covered ? probe.z : backing_z;
                EXPECT_NEAR(depth.pixels.at(4 * probe.pixel()), (z - camera_z - near_z) / (far_z - near_z), .00002F);
                if (covered)
                    EXPECT_EQ(image.pixels.at(4 * probe.pixel() + 1), static_cast<float>(probe.triangle));
            }
            continue;
        }
        for (auto const& probe : posed) {
            if (!covered_by_paint(probe, hole))
                continue;
            auto const t = probe.triangle;
            if (output == Output::Uv0) {
                EXPECT_NEAR(image.pixels.at(4 * probe.pixel()), .875F, .00002F);
                EXPECT_NEAR(image.pixels.at(4 * probe.pixel() + 1), t == 0 ? .25F : .75F, .00002F);
            } else if (output == Output::Normals) {
                // [204,128,230] in the mirrored tangent frames described above.
                float const length = std::sqrt(153.F * 153.F + 1.F + 205.F * 205.F);
                check_rgb(image, probe, {(t == 0 ? 153.F : 1.F) / length, (t == 0 ? 1.F : 153.F) / length, -205.F / length});
            } else {
                check_rgb(image, probe, paint(output == Output::BaseColor ? 2 + t : 6, 1 + 2 * t));
            }
        }
    }
}

void check_paint_shadows(Renderer& view, scene::Camera const& camera, test::PrimaryCase provider, unsigned hole, FrameOptions frame) {
    // In 1/32 m units the point light is (69,0,-30). Projecting the
    // two front probes onto z=40 gives (69,-35) and (20,42), both
    // directly visible outside the chart's [-32,32] vertical range.
    for (auto method : {Technique::Hard, Technique::RayTraced}) {
        SCOPED_TRACE(static_cast<int>(method));
        frame.technique = method;
        frame.ambient_occlusion = false;
        provider.apply(frame);
        frame.debug_light = 1;
        select_frame_output(frame, Output::ShadowVisibility);
        ASSERT_NO_FATAL_FAILURE(check_draw(view, camera, frame, provider));
        ASSERT_EQ(view.frame_plan().effective.gpu_geometry, frame.gpu_geometry);
        ASSERT_EQ(view.frame_plan().visibility.effective,
                  method == Technique::Hard ? FrameProvider::HardShadows : FrameProvider::RayTracedShadows);
        ASSERT_EQ(view.frame_plan().trace_local_shadows, method == Technique::RayTraced);
        auto const visibility = view.capture_linear(frame.output);
        auto const hits = frame.gpu_geometry ? view.capture_source_hits() : std::vector<Renderer::SourceHit>{};
        for (auto const& probe : posed) {
            if (!probe.covered) {
                continue;
            }
            auto const receiver =
                probe.triangle == 0 ? (height / 2 + 35) * width + width / 2 + 69 : (height / 2 - 42) * width + width / 2 + 20;
            if (frame.gpu_geometry) {
                auto const& hit = hits.at(receiver);
                EXPECT_EQ(hit.entity, backing);
                EXPECT_EQ(hit.triangle == ~0U, frame.mesh_page_budget_kib == 1U);
            }
            EXPECT_NEAR(visibility.pixels.at(4 * receiver), covered_by_paint(probe, hole) ? 0.F : 1.F, .01F) << probe.name;
        }
    }
}

// Put the posed chart after a paged receiver. Expanding pages can move
// the chart's physical row without changing its material or source faces.
void check_paged_cutout(Renderer& view, scene::RenderWorldSnapshot const& first, scene::RenderWorldSnapshot const& next) {
    auto relief = scene::geometry_fixture("geo-relief").sections.front();
    relief.id = backing;
    relief.primitive = 17;
    // Stay within 2.5 mm of the original receiver, moving the shadow
    // probes by less than .1 pixel. Offset XY by 1/16 of a grid cell so
    // every camera probe lands inside that cell's first triangle.
    test::set_scale(relief, {1, 1, 1 / 32.F});
    test::set_translation(relief, {-1 / 128.F, -1 / 256.F, backing_z});
    FrameOptions frame{.technique = Technique::Off, .output = Output::Uv0, .ambient_occlusion = false};
    frame.mesh_cluster_culling = frame.gpu_geometry = true;
    frame.static_mesh_lod_error_pixels = .00001F;
    frame.recover_mesh_detail = false;
    for (unsigned hole : {3U, 2U}) {
        SCOPED_TRACE(hole);
        auto world = hole == 3 ? first : next;
        world.sections = {relief, world.sections.front()};
        test::publish(view, world, true);
        auto const& chart = world.sections.back();
        // Change just the mask between the two fully funded draws.
        for (bool reduced : {hole == 3, hole != 3}) {
            SCOPED_TRACE(reduced);
            frame.mesh_page_budget_kib = reduced ? 1U : 32768U;
            ASSERT_NO_FATAL_FAILURE(check_draw(view, world.camera, frame, test::visibility_buffer));
            ASSERT_TRUE(view.frame_plan().effective.gpu_geometry);
            auto const& pages = view.mesh_lods().paging;
            ASSERT_EQ(pages.routing.paged, 1U);
            ASSERT_EQ(pages.routing.material, 1U);
            ASSERT_EQ(pages.unmet_pages > 0, reduced);
            auto const hits = view.capture_source_hits();
            auto const uv = view.capture_linear(Output::Uv0);
            for (auto const& probe : posed) {
                SCOPED_TRACE(probe.name);
                bool const  covered = covered_by_paint(probe, hole);
                auto const& hit = hits.at(probe.pixel());
                EXPECT_EQ(hit.entity, covered ? chart.id : backing);
                EXPECT_EQ(hit.primitive, covered ? chart.primitive : relief.primitive);
                // The 128 x 128 grid spans 16 x 8 m with 4 x 2 pixels
                // per cell. Both UV components are affine in screen XY.
                auto const cell = static_cast<unsigned>(128 * (64 + probe.y32 / 2) + (256 + probe.x32) / 4);
                EXPECT_EQ(hit.triangle, covered ? probe.triangle : reduced ? ~0U : 2 * cell);
                float const u = covered ? .875F : (256.25F + probe.x32) / 512.F;
                float const v = covered ? (probe.triangle == 0 ? .25F : .75F) : (128.125F + probe.y32) / 256.F;
                EXPECT_NEAR(uv.pixels.at(4 * probe.pixel()), u, .0006F);
                EXPECT_NEAR(uv.pixels.at(4 * probe.pixel() + 1), v, .0006F);
            }
            ASSERT_NO_FATAL_FAILURE(check_paint_shadows(view, world.camera, test::visibility_buffer, hole, frame));
        }
    }
}

void check_reflected_paint(Renderer& view, scene::RenderWorldSnapshot world, unsigned hole) {
    using namespace DirectX;
    // Mirror z=x turns the orthographic +Z ray into +X. Move the chart
    // and backing off screen, preserving each probe in the reflected view.
    auto const reflected = XMMatrixSet(0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 0, 5, 0, 0, 1);
    for (auto& section : world.sections)
        XMStoreFloat4x4(&section.transform, XMLoadFloat4x4(&section.transform) * reflected);
    auto mirror = test::section(902, assets::PrimitiveKind::Plane);
    mirror.transform = {8, 0, 8, 0, .70710678F, 0, -.70710678F, 0, 0, 4, 0, 0, 0, 0, 0, 1};
    mirror.material.metallic = 1;
    mirror.material.roughness = 0;
    world.sections.push_back(mirror);
    world.lights.clear();
    test::publish(view, world, true);
    FrameOptions frame{.technique = Technique::Off,
                       .output = Output::Reflections,
                       .ambient_occlusion = false,
                       .specular_indirect = scene::SpecularIndirect::RayTraced};
    ASSERT_NO_FATAL_FAILURE(check_draw(view, world.camera, frame, test::visibility_buffer));
    ASSERT_EQ(view.frame_plan().specular.effective, FrameProvider::RayTracedReflections);
    ASSERT_TRUE(view.frame_plan().executes(Stage::Reflections));
    auto const image = view.capture_linear(frame.output);
    for (auto const& probe : posed) {
        EXPECT_GT(image.pixels.at(4 * probe.pixel() + 3), 0.F) << probe.name;
        check_rgb(image, probe, covered_by_paint(probe, hole) ? paint(6, 1 + 2 * probe.triangle) : behind);
    }
}
} // namespace

TEST(RendererCanonicalGltfGpu, PosedChartCoverageAndSourceHits) {
    test::TestDirectory temp;
    graphics::Device    device(test::validation());
    Renderer            view(device, test::shader_assets());
    view.resize(width, height);
    for (auto path : {"chart.gltf", "chart.glb"}) {
        SCOPED_TRACE(path);
        Fixture     fixture(temp.path() / path, path);
        auto const& mesh = fixture.mesh();
        auto const  bind_world = fixture.evaluate(0.F);
        auto const  posed_world = fixture.evaluate(1.F);
        ASSERT_EQ(posed_world.sections.size(), 1U);
        ASSERT_EQ(posed_world.sections.front().id, fixture.entity);
        ASSERT_TRUE(posed_world.sections.front().mesh->deformation_active);
        ASSERT_EQ(posed_world.sections.front().material.alpha_cutoff, .5F);

        // Removing the cutoff proves the misses sample behind the mask and
        // inside the exact posed triangles, rather than outside their outline.
        auto opened = posed_world;
        opened.sections.front().material.alpha_cutoff = 0.F;
        for (auto provider : test::primary_cases) {
            SCOPED_TRACE(provider.label);
            ASSERT_NO_FATAL_FAILURE(check_hits(view, bind_world, fixture.entity, *mesh.canonical, rest, provider, false));
            ASSERT_NO_FATAL_FAILURE(check_hits(view, posed_world, fixture.entity, *mesh.canonical, posed, provider, true));
            ASSERT_NO_FATAL_FAILURE(check_hits(view, opened, fixture.entity, *mesh.canonical, posed, provider, false, true));
        }
    }
}

TEST(RendererCanonicalGltfGpu, TexturedCutoutAcrossReimport) {
    test::TestDirectory temp;
    Fixture             fixture(temp.path(), "chart.gltf", false, 3U);
    graphics::Device    device(test::validation());
    auto                resources = std::make_shared<RenderResources>(device);
    Renderer            view(device, test::shader_assets(), resources);
    Renderer            retained(device, test::shader_assets(), resources);
    auto const          first = with_backing(fixture.evaluate(1.F));
    auto const          frame = geometry_fixture_options(Output::TriangleIdentity);
    for (auto* reader : {&view, &retained}) {
        reader->resize(width, height);
        test::publish(*reader, first, true);
        ASSERT_NO_FATAL_FAILURE(check_draw(*reader, first.camera, frame, test::visibility_buffer));
    }
    scene::RenderWorldSnapshot next;
    test::run_with_gpu_held(device, [&] {
        device.begin();
        retained.record(first.camera, frame);
        view.record(first.camera, frame);
        device.submit(false);
        auto const pending = device.last_submission();
        next = with_backing(fixture.reimport_cutout(2));
        EXPECT_FALSE(device.submission_complete(pending));
    });
    test::publish(view, next, true);
    device.wait_idle();
    auto const old_ids = retained.capture_surface_ids();
    EXPECT_EQ(old_ids.pixels.at(posed[0].pixel()), fixture.entity);
    EXPECT_EQ(old_ids.pixels.at(posed[1].pixel()), backing);
    for (auto provider : test::primary_cases) {
        SCOPED_TRACE(provider.label);
        ASSERT_NO_FATAL_FAILURE(check_paint(retained, first, provider, 3));
        ASSERT_NO_FATAL_FAILURE(check_paint_shadows(retained, first.camera, provider, 3, {}));
        ASSERT_NO_FATAL_FAILURE(check_paint(view, next, provider, 2));
        ASSERT_NO_FATAL_FAILURE(check_paint_shadows(view, next.camera, provider, 2, {}));
    }
    ASSERT_NO_FATAL_FAILURE(check_reflected_paint(retained, first, 3));
    ASSERT_NO_FATAL_FAILURE(check_reflected_paint(view, next, 2));
    ASSERT_NO_FATAL_FAILURE(check_paged_cutout(view, first, next));

    // Selecting UV0 instead would miss both holes, a positive control
    // against accidentally proving only the vertex alpha mask.
    next.sections.front().material.base_color_texture.texcoord = 0;
    test::publish(view, next, true);
    ASSERT_NO_FATAL_FAILURE(check_draw(view, next.camera, frame, test::visibility_buffer));
    auto const ids = view.capture_surface_ids();
    for (auto const& probe : posed)
        EXPECT_EQ(ids.pixels.at(probe.pixel()), probe.covered ? fixture.entity : backing) << probe.name;
}
