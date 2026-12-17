#include "tests/support/graphics.h"
#include "engine/platform/png.h"
#include "engine/renderer/frame/renderer.h"
#include "engine/scene/geometry_fixture.h"

#include <numeric>
#include <stdexcept>

namespace {
using namespace tajs;
using namespace tajs::renderer;

TEST(RendererFramePlan, CullingDecisionGrid) {
    CullingDecisions decisions;
    EXPECT_TRUE(decisions.grid().rgba.empty());
    EXPECT_THROW((void)decisions.grid(0), std::invalid_argument);
    decisions.rows = {{0, 0, 3, false, false}, {1, 0, 3, false, true}, {2, 0, 3, true, false}, {3, 0, 3, true, true}};
    EXPECT_EQ(decisions.counts().recovered, 0U);
    EXPECT_EQ(decisions.counts().final_visible, 2U);
    EXPECT_EQ(decisions.grid().rgba, (std::vector<std::uint8_t>{64, 64, 64, 255, 64, 64, 64, 255, 0, 220, 80, 255, 0, 220, 80, 255}));
    decisions.prediction_measured = true;
    auto const counts = decisions.counts();
    EXPECT_EQ(counts.predicted, 2U);
    EXPECT_EQ(counts.recovered, 1U);
    EXPECT_EQ(counts.repeated, 1U);
    auto const grid = decisions.grid(3);
    EXPECT_EQ(grid.width, 3U);
    EXPECT_EQ(grid.height, 2U);
    EXPECT_EQ(grid.rgba,
              (std::vector<std::uint8_t>{64, 64, 64, 255, 255, 128, 0, 255, 48, 96, 255, 255, 0, 225, 225, 255, 0, 0, 0, 0, 0, 0, 0, 0}));
}

TEST(RendererVisibilityPipelineGpu, CullingDecisionGrid) {
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    view.resize(320, 180);
    auto world = scene::geometry_fixture("geo-grid", 128U * 128U);
    world.camera.position.x = 1.5F;
    auto frame = geometry_fixture_options(Output::SurfaceId);
    frame.gpu_frustum_culling = true;
    frame.gpu_occlusion_culling = false;
    view.set_capture_world(world, {&frame, 1});
    view.draw(world.camera, frame);
    auto const decisions = view.capture_culling_decisions();
    ASSERT_FALSE(decisions.prediction_measured);
    ASSERT_EQ(decisions.rows.size(), world.sections.size());
    auto const counts = view.capture_culling_counts();
    auto const total = std::accumulate(counts.begin(), counts.end(), 0U);
    EXPECT_GT(total, 0U);
    EXPECT_LT(total, world.sections.size());
    EXPECT_EQ(decisions.counts().final_visible, total);
    auto const grid = decisions.grid(128);
    ASSERT_EQ(grid.rgba.size(), 4U * world.sections.size());
    for (unsigned i = 0; i < world.sections.size(); ++i) {
        auto const& row = decisions.rows[i];
        EXPECT_EQ(row.source_row, i);
        EXPECT_EQ(row.first_index, 0U);
        EXPECT_EQ(row.index_count, 36U);
        EXPECT_EQ(grid.rgba[i * 4 + 1], row.submitted ? 220 : 64);
    }
    test::TestDirectory evidence;
    platform::write_png(evidence.path() / "frustum.png", grid.width, grid.height, grid.rgba);
    auto const baseline = view.capture_visibility();
    frame.gpu_occlusion_culling = true;
    frame.depth_prediction = DepthPrediction::Enabled;
    view.draw(world.camera, frame);
    EXPECT_FALSE(view.capture_culling_decisions().prediction_measured);
    frame.depth_prediction = DepthPrediction::Measure;
    view.draw(world.camera, frame);
    auto const measured = view.capture_culling_decisions();
    ASSERT_TRUE(measured.prediction_measured);
    auto const summary = measured.counts();
    EXPECT_GT(summary.repeated, 0U);
    EXPECT_EQ(summary.final_visible, summary.repeated + summary.recovered);
    EXPECT_EQ(summary.candidates, world.sections.size());
    auto const result = view.capture_visibility();
    EXPECT_EQ(result.identities, baseline.identities);
    EXPECT_EQ(result.depth, baseline.depth);
    frame.depth_prediction = DepthPrediction::Enabled;
    view.draw(world.camera, frame);
    EXPECT_FALSE(view.capture_culling_decisions().prediction_measured);
    view.resize(160, 90);
    EXPECT_THROW((void)view.capture_culling_decisions(), std::logic_error);
}
}
