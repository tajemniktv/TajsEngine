#include "tests/support/graphics.h"
#include "engine/graphics/diagnostics/pipeline_statistics.h"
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

TEST(RendererVisibilityPipelineGpu, OrderedInstancedBlockRecovery) {
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    view.resize(384, 216);
    constexpr auto rows = 4U * IndirectDrawLayout::instance_block_rows;
    auto           world = scene::geometry_fixture("geo-grid", rows + 257U);
    auto           frame = geometry_fixture_options(Output::SurfaceId);
    frame.gpu_frustum_culling = false;
    view.set_capture_world(world, {&frame, 1});
    view.draw(world.camera, frame);
    auto const truth = view.capture_visibility();
    frame.gpu_frustum_culling = frame.gpu_occlusion_culling = true;
    frame.depth_prediction = DepthPrediction::OrderedPrefix;
    view.draw(world.camera, frame);
    auto const completed = view.latest_completed_frame();
    ASSERT_TRUE(completed);
    ASSERT_EQ(completed->plan.effective.depth_prediction, DepthPrediction::OrderedPrefix);
    auto const& draws = completed->workload.submissions;
    auto const& initial = draws[static_cast<unsigned>(Stage::DepthPrepass)];
    auto const& recovery = draws[static_cast<unsigned>(Stage::OcclusionCulling)];
    EXPECT_EQ(initial.indirect, 2U);
    EXPECT_EQ(recovery.indirect, 3U);
    EXPECT_EQ(initial.candidates, rows / 2);
    EXPECT_EQ(recovery.candidates, rows / 2 + 257U);
    auto const actual = view.capture_visibility();
    EXPECT_EQ(actual.depth, truth.depth);
    EXPECT_EQ(actual.identities, truth.identities);

    // Cover the entire suffix with the first box except for one equal-depth
    // duplicate. That duplicate must pass conservative Hi-Z and lose LESS.
    world = scene::geometry_fixture("geo-overlap", rows + 257U);
    auto& wall = world.sections.front();
    wall.transform._11 = wall.transform._22 = 8.F;
    wall.bounds = scene::mesh_bounds(*wall.mesh, DirectX::XMLoadFloat4x4(&wall.transform));
    world.bounds.min = wall.bounds.min;
    world.bounds.max.x = wall.bounds.max.x;
    world.bounds.max.y = wall.bounds.max.y;
    world.sections.back().transform = wall.transform;
    world.sections.back().bounds = wall.bounds;
    view.set_capture_world(world, {&frame, 1});
    view.draw(world.camera, frame);
    auto const decisions = view.capture_culling_decisions();
    ASSERT_EQ(decisions.rows.size(), world.sections.size());
    EXPECT_TRUE(decisions.rows.back().submitted);
    EXPECT_EQ(std::ranges::count_if(decisions.rows.begin() + rows, decisions.rows.end(), &CullingDecision::submitted), 1);
    auto const winners = view.capture_surface_ids();
    EXPECT_EQ(std::ranges::count(winners.pixels, wall.id), winners.pixels.size());

    // Expose one real scanline next to the padded part of the pyramid.
    // The last box sits behind the wall and must now survive recovery.
    wall.transform._42 = 3.F + world.camera.orthographic_height_m / 216.F;
    wall.bounds = scene::mesh_bounds(*wall.mesh, DirectX::XMLoadFloat4x4(&wall.transform));
    world.bounds.max.y = wall.bounds.max.y;
    auto& rear = world.sections.back();
    rear.transform._43 = float(world.sections.size() - 1);
    rear.bounds = scene::mesh_bounds(*rear.mesh, DirectX::XMLoadFloat4x4(&rear.transform));
    view.set_capture_world(world, {&frame, 1});
    view.draw(world.camera, frame);
    EXPECT_TRUE(view.capture_culling_decisions().rows.back().submitted);
    auto const exposed = view.capture_surface_ids();
    EXPECT_EQ(std::ranges::count(exposed.pixels, rear.id), 384);
    frame.depth_prediction = DepthPrediction::Off;
    frame.gpu_frustum_culling = frame.gpu_occlusion_culling = false;
    view.draw(world.camera, frame);
    EXPECT_EQ(exposed.pixels, view.capture_surface_ids().pixels);

    // Every level of these odd extents has a partial cell. Expose both
    // the final column and the final scanline. Neither may be dropped.
    constexpr unsigned w = 257, h = 129;
    view.resize(w, h);
    wall.transform._41 = -3.F - world.camera.orthographic_width_m / float(w);
    wall.transform._42 = 3.F + world.camera.orthographic_height_m / float(h);
    wall.bounds = scene::mesh_bounds(*wall.mesh, DirectX::XMLoadFloat4x4(&wall.transform));
    world.bounds.min.x = wall.bounds.min.x;
    world.bounds.max.y = wall.bounds.max.y;
    view.set_capture_world(world, {&frame, 1});
    view.draw(world.camera, frame);
    auto const border = view.capture_surface_ids();
    ASSERT_EQ(std::ranges::count(border.pixels, rear.id), w + h - 1);
    frame.gpu_frustum_culling = frame.gpu_occlusion_culling = true;
    frame.depth_prediction = DepthPrediction::OrderedPrefix;
    view.draw(world.camera, frame);
    EXPECT_EQ(view.capture_surface_ids().pixels, border.pixels);
    frame.depth_prediction = DepthPrediction::Enabled;
    view.draw(world.camera, frame);
    ASSERT_EQ(view.frame_plan().effective.depth_prediction, DepthPrediction::Enabled);
    EXPECT_EQ(view.capture_surface_ids().pixels, border.pixels);
}

TEST(RendererVisibilityPipelineGpu, CompletePredictionSkipsReplay) {
    graphics::Device             device(test::validation());
    graphics::PipelineStatistics queries(device);
    Renderer                     view(device, test::shader_assets());
    view.resize(384, 216);
    auto frame = geometry_fixture_options(Output::SurfaceId);
    frame.gpu_occlusion_culling = true;
    frame.depth_prediction = DepthPrediction::Enabled;
    // Include a partial last block and an unaligned end of argument data.
    auto world = scene::geometry_fixture("geo-grid", IndirectDrawLayout::block_rows + 257U);
    view.set_capture_world(world, {&frame, 1});
    auto measure = [&] {
        view.prepare(world.camera, frame);
        auto& list = device.begin();
        queries.begin(list);
        view.record(world.camera, frame);
        queries.end(list);
        device.submit(true);
        view.collect_diagnostics();
        return queries.result().IAPrimitives;
    };
    for (bool wave : {false, true}) {
        frame.wave_culling = wave;
        view.reset_surface_history();
        auto const cold = measure();
        ASSERT_GT(cold, 0U);
        auto const truth = view.capture_visibility();
        EXPECT_EQ(measure(), cold);
        ASSERT_EQ(view.frame_plan().effective.depth_prediction, DepthPrediction::Enabled);
        auto const result = view.capture_visibility();
        EXPECT_EQ(result.depth, truth.depth);
        EXPECT_EQ(result.identities, truth.identities);
        frame.depth_prediction = DepthPrediction::Measure;
        EXPECT_EQ(measure(), cold + 12U * world.sections.size());
        EXPECT_EQ(view.capture_depth_prediction().predicted, world.sections.size());
        frame.depth_prediction = DepthPrediction::Enabled;
    }
    world = scene::geometry_fixture("geo-partial", IndirectDrawLayout::block_rows + 257U);
    view.set_capture_world(world, {&frame, 1});
    for (bool wave : {false, true}) {
        frame.wave_culling = wave;
        view.reset_surface_history();
        auto const cold = measure();
        auto const truth = view.capture_visibility();
        auto const warm = measure();
        auto const result = view.capture_visibility();
        ASSERT_EQ(result.depth, truth.depth);
        ASSERT_EQ(result.identities, truth.identities);
        auto const candidates = view.capture_culling_decisions().counts();
        ASSERT_GT(candidates.final_visible, 1U);
        ASSERT_LT(candidates.final_visible, candidates.candidates);
        EXPECT_EQ(warm + 12U * (candidates.candidates - candidates.final_visible), cold);
    }
}

TEST(RendererVisibilityPipelineGpu, CompactDepthHistoryAdmission) {
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    view.resize(1920, 1080);
    auto world = scene::geometry_fixture("geo-partial", 129);
    auto frame = geometry_fixture_options(Output::SurfaceId);
    view.set_capture_world(world, {&frame, 1});
    view.draw(world.camera, frame);
    auto const truth = view.capture_visibility();
    device.wait_idle();
    auto const bytes = [&] { return device.gpu_memory_snapshot().subsystem(graphics::MemorySubsystem::Visibility).allocated_bytes; };
    auto const before = bytes();
    // 1024 squared R32 with mip chain fits this allowance. The previous
    // 2048 squared history needed over 16 MiB for the base alone.
    constexpr auto budget = 8U * 1024U * 1024U;
    device.set_optional_growth_limit(budget);
    frame.gpu_occlusion_culling = true;
    frame.depth_prediction = DepthPrediction::Enabled;
    view.draw(world.camera, frame);
    ASSERT_TRUE(view.frame_plan().executes(Stage::DepthPyramid));
    EXPECT_GT(bytes(), before);
    EXPECT_LE(bytes(), before + budget);
    view.draw(world.camera, frame);
    ASSERT_EQ(view.frame_plan().effective.depth_prediction, DepthPrediction::Enabled);
    auto const warm = view.capture_visibility();
    EXPECT_EQ(warm.depth, truth.depth);
    EXPECT_EQ(warm.identities, truth.identities);
    // Extremely small viewports still need at least one valid mip.
    for (auto extent : {1U, 2U, 3U, 5U, 17U}) {
        view.resize(extent, 1U);
        frame.gpu_occlusion_culling = false;
        frame.depth_prediction = DepthPrediction::Off;
        view.draw(world.camera, frame);
        auto const tiny = view.capture_visibility();
        frame.gpu_occlusion_culling = true;
        frame.depth_prediction = DepthPrediction::Enabled;
        view.draw(world.camera, frame);
        view.draw(world.camera, frame);
        ASSERT_EQ(view.frame_plan().effective.depth_prediction, DepthPrediction::Enabled);
        auto const result = view.capture_visibility();
        EXPECT_EQ(result.depth, tiny.depth);
        EXPECT_EQ(result.identities, tiny.identities);
    }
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
