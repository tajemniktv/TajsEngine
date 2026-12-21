#include "tests/support/posed_chart.h"
#include "tests/support/graphics.h"
#include "tests/support/primary_cases.h"
#include "tests/support/render_fixture.h"
#include "engine/assets/canonical_mesh.h"

#include <array>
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
