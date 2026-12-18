#include "tests/support/graphics.h"
#include "engine/graphics/diagnostics/pipeline_statistics.h"
#include "engine/platform/png.h"
#include "engine/renderer/frame/renderer.h"
#include "engine/renderer/geometry/render_resources.h"
#include "engine/renderer/visibility/frustum_culling.h"
#include "engine/scene/geometry_fixture.h"

#include <algorithm>
#include <numeric>
#include <stdexcept>

namespace {
using namespace tajs;
using namespace tajs::renderer;

TEST(RendererVisibilityPipelineGpu, PhysicalPartialDetail) {
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    view.resize(512, 256);
    auto world = scene::geometry_fixture("geo-relief");
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 16;
    world.camera.orthographic_height_m = 8;
    auto frame = geometry_fixture_options(Output::PageResidency);
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.static_mesh_lod_error_pixels = .00001F;
    frame.mesh_page_budget_kib = 32768;
    view.set_capture_world(world, {&frame, 1});
    auto select = [&](unsigned budget) {
        frame.mesh_page_budget_kib = budget;
        view.draw(world.camera, frame);
        return view.mesh_lods().paging;
    };
    auto const full = select(32768);
    ASSERT_TRUE(full.fully_resident);
    auto const exact = view.capture_source_hits();
    auto const single = select(256);
    ASSERT_EQ(single.resident, 1U);
    ASSERT_EQ(single.partial_pages, 0U);
    auto const pinned = select(1);
    ASSERT_EQ(pinned.resident, 0U);
    // Find a sub-page budget independently of the vertex stride. The fixed
    // scene has a single visible page carrier and seven ordinary pages.
    unsigned budget = 0;
    for (unsigned kib = 8; kib < 256; kib += 8) {
        if (select(kib).partial_pages) {
            budget = kib;
            break;
        }
    }
    ASSERT_GT(budget, 0U);
    for (unsigned pass = 0; pass < 2; ++pass) {
        auto const mixed = select(budget);
        EXPECT_EQ(mixed.partial_pages, 1U);
        EXPECT_EQ(mixed.resident, 1U);
        EXPECT_EQ(mixed.degraded, 1U);
        EXPECT_FALSE(mixed.fully_resident);
        EXPECT_EQ(mixed.fallback, MeshPageFallback::DetailBudget);
        EXPECT_LE(mixed.resident_bytes, budget * 1024U);
        EXPECT_LT(mixed.resident_bytes, single.resident_bytes);
        EXPECT_LT(mixed.committed_bytes, single.committed_bytes);
        EXPECT_EQ(mixed.pinned_bytes, pinned.pinned_bytes);
        EXPECT_EQ(mixed.committed_bytes, mixed.resident_bytes + mixed.pinned_bytes + mixed.allocation_slack_bytes);
        auto const hits = view.capture_source_hits();
        auto const backing = view.capture_linear(Output::PageResidency);
        ASSERT_EQ(hits.size(), exact.size());
        unsigned leaves = 0, parents = 0;
        for (std::size_t i = 0; i < hits.size(); ++i) {
            ASSERT_EQ(hits[i].entity, world.sections.front().id);
            if (backing.pixels[4 * i] != float(scene::PageResidency::Detail))
                continue;
            if (hits[i].triangle == ~0U)
                ++parents;
            else {
                ASSERT_EQ(hits[i], exact[i]);
                ++leaves;
            }
        }
        EXPECT_GT(leaves, 0U);
        EXPECT_GT(parents, 0U);
        EXPECT_EQ(leaves + parents, hits.size() / 8);
        auto const dropped = select(1);
        EXPECT_EQ(dropped.resident, 0U);
        EXPECT_EQ(dropped.partial_pages, 0U);
        EXPECT_EQ(dropped.degraded, 0U);
        auto const restored = select(32768);
        EXPECT_TRUE(restored.fully_resident);
        EXPECT_EQ(restored.partial_pages, 0U);
        EXPECT_EQ(restored.degraded, 0U);
        EXPECT_TRUE(view.capture_source_hits() == exact);
    }
    device.wait_idle();
}

TEST(RendererVisibilityPipelineGpu, MultiPagePartialDetail) {
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    view.resize(512, 256);
    auto world = scene::geometry_fixture("geo-relief");
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 16;
    world.camera.orthographic_height_m = 8;
    auto frame = geometry_fixture_options(Output::PageResidency);
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.static_mesh_lod_error_pixels = .00001F;
    frame.mesh_page_budget_kib = 32768;
    view.set_capture_world(world, {&frame, 1});
    auto select = [&](unsigned budget) {
        frame.mesh_page_budget_kib = budget;
        view.draw(world.camera, frame);
        auto const pages = view.mesh_lods().paging;
        EXPECT_LE(pages.resident_bytes, budget * 1024U);
        EXPECT_EQ(pages.committed_bytes, pages.pinned_bytes + pages.resident_bytes + pages.allocation_slack_bytes);
        EXPECT_EQ(pages.resident + pages.over_budget, pages.requested);
        EXPECT_EQ(pages.partial_pages, pages.degraded);
        return pages;
    };
    auto const full = select(32768);
    ASSERT_EQ(full.pages, 8U);
    ASSERT_TRUE(full.fully_resident);
    auto const exact = view.capture_source_hits();
    unsigned   mixed = 0, combined = 0;
    for (unsigned budget = 16; budget < 512; budget += 8) {
        auto const pages = select(budget);
        if (!mixed && pages.partial_pages >= 2)
            mixed = budget;
        if (!combined && pages.partial_pages && pages.resident > pages.partial_pages)
            combined = budget;
        if (mixed && combined)
            break;
    }
    ASSERT_GT(mixed, 0U);
    ASSERT_GT(combined, 0U);
    for (auto budget : {mixed, combined, 1U, combined, mixed, 32768U}) {
        SCOPED_TRACE(budget);
        auto const pages = select(budget);
        if (budget == mixed)
            EXPECT_GE(pages.partial_pages, 2U);
        if (budget == combined) {
            EXPECT_GT(pages.resident, pages.partial_pages);
            EXPECT_GE(pages.partial_pages, 1U);
        }
        auto const hits = view.capture_source_hits();
        auto const backing = view.capture_linear(Output::PageResidency);
        ASSERT_EQ(hits.size(), exact.size());
        unsigned leaves = 0, parents = 0, pinned = 0;
        for (std::size_t i = 0; i < hits.size(); ++i) {
            ASSERT_EQ(hits[i].entity, world.sections.front().id);
            if (backing.pixels[4 * i] == float(scene::PageResidency::Pinned)) {
                ++pinned;
                ASSERT_EQ(hits[i].triangle, ~0U);
            } else if (hits[i].triangle == ~0U)
                ++parents;
            else {
                ASSERT_EQ(hits[i], exact[i]);
                ++leaves;
            }
        }
        auto const pixels = hits.size() / pages.pages;
        EXPECT_EQ(pinned, pages.over_budget * pixels);
        if (budget == 1U) {
            EXPECT_EQ(pages.resident, 0U);
            EXPECT_EQ(pages.partial_pages, 0U);
            EXPECT_EQ(pinned, hits.size());
        } else if (budget == 32768U) {
            EXPECT_TRUE(pages.fully_resident);
            EXPECT_EQ(leaves, hits.size());
            EXPECT_EQ(pages.partial_pages, 0U);
        } else {
            EXPECT_GT(leaves, (pages.resident - pages.partial_pages) * pixels);
            EXPECT_GT(parents, 0U);
            EXPECT_LT(parents, pages.partial_pages * pixels);
            EXPECT_EQ(pages.fallback, MeshPageFallback::DetailBudget);
        }
    }
    device.wait_idle();
}

TEST(RendererVisibilityPipelineGpu, ResidentDetailCommandBudget) {
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    view.resize(512, 256);
    auto world = scene::geometry_fixture("geo-relief");
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 16;
    world.camera.orthographic_height_m = 8;
    auto frame = geometry_fixture_options(Output::PageResidency);
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.static_mesh_lod_error_pixels = .00001F;
    frame.mesh_page_budget_kib = 32768;
    view.set_capture_world(world, {&frame, 1});
    view.draw(world.camera, frame);
    ASSERT_TRUE(view.mesh_lods().paging.fully_resident);
    auto const bytes = view.mesh_lods().paging.resident_bytes;
    auto const exact = view.capture_source_hits();
    auto const full = view.capture_culling_decisions();
    auto const leaves = static_cast<unsigned>(std::ranges::count(full.rows, true, &CullingDecision::submitted));
    ASSERT_EQ(leaves, 512U);
    for (auto limit : {leaves - 1, 0U, leaves, leaves - 1, ~0U}) {
        SCOPED_TRACE(limit);
        frame.geometry_detail_commands = limit;
        view.draw(world.camera, frame);
        auto const decisions = view.capture_culling_decisions();
        ASSERT_EQ(decisions.detail.limit, limit);
        ASSERT_EQ(decisions.rows.size(), full.rows.size());
        EXPECT_EQ(bytes, view.mesh_lods().paging.resident_bytes);
        ASSERT_TRUE(view.mesh_lods().paging.fully_resident);
        if (limit != ~0U) {
            EXPECT_EQ(decisions.detail.admitted, limit);
            EXPECT_EQ(decisions.detail.rejected, leaves - limit);
        }
        unsigned excluded = 0, recovered = 0;
        for (std::size_t i = 0; i < full.rows.size(); ++i) {
            excluded += full.rows[i].submitted && !decisions.rows[i].submitted;
            recovered += !full.rows[i].submitted && decisions.rows[i].submitted;
        }
        auto const hits = view.capture_source_hits();
        ASSERT_EQ(hits.size(), exact.size());
        unsigned fallback = 0;
        for (std::size_t i = 0; i < hits.size(); ++i) {
            ASSERT_EQ(hits[i].entity, world.sections.front().id);
            if (hits[i].triangle == ~0U)
                ++fallback;
            else
                ASSERT_EQ(hits[i], exact[i]);
        }
        if (limit == leaves - 1) {
            EXPECT_EQ(decisions.detail.incomplete_parents, 1U);
            EXPECT_GT(excluded, 1U);
            EXPECT_EQ(recovered, 1U);
            EXPECT_GT(fallback, 0U);
            EXPECT_LT(fallback, hits.size());
        } else if (!limit) {
            EXPECT_EQ(excluded, leaves);
            EXPECT_GT(recovered, 0U);
            EXPECT_EQ(fallback, hits.size());
        } else {
            EXPECT_EQ(recovered + excluded, 0U);
            EXPECT_EQ(fallback, 0U);
        }
    }
    device.wait_idle();
}

TEST(RendererVisibilityPipelineGpu, MissingChildRecovery) {
    graphics::Device device(test::validation());
    RenderResources  resources(device);
    FrustumCulling   culling(device, test::shader_assets());
    // Commands 0 and 1 are siblings inside one mesh. Their parent 2
    // and packed meshes 3 and 4 share root 5. Pair 6/7 is independent.
    std::array<CullingBatch, 5>  batches{{{.first = 0, .count = 1, .index_count = 9, .command_count = 3},
                                          {.first = 1, .count = 1, .index_count = 3, .first_command = 3, .pool = 1},
                                          {.first = 2, .count = 1, .index_count = 3, .first_command = 4, .first_index = 3, .pool = 1},
                                          {.first = 3, .count = 1, .index_count = 3, .first_command = 5},
                                          {.first = 4, .count = 1, .index_count = 6, .first_command = 6, .command_count = 2}}};
    std::vector<CullingCommand>  commands{{0, 1, 3, 0, 0, 0, 0, 2}, {1, 1, 3, 0, 3, 0, 0, 2},       {2, 1, 3, 0, 6, 0, 0, 5, 1.F},
                                          {3, 1, 3, 1, 0, 0, 0, 5}, {4, 1, 3, 2, 0, 0, 0, 5},       {5, 1, 3, 3, 0, 0, 0, ~0U, 2.F},
                                          {6, 1, 3, 4, 0, 0, 0, 7}, {7, 1, 3, 4, 3, 0, 0, ~0U, 1.F}};
    std::array<CullingBounds, 8> boxes;
    boxes.fill({{-.1F, -.1F, .1F}, {.1F, .1F, .2F}, 1});
    culling.publish(culling.prepare(boxes, batches, commands, batches.size()));
    ASSERT_EQ(batches[1].submission_span, 2U);
    for (bool wave : {false, true}) {
        if (wave && !device.capabilities().wave_operations)
            continue;
        SCOPED_TRACE(wave);
        auto frame = geometry_fixture_options(Output::SurfaceId);
        frame.gpu_frustum_culling = true;
        frame.wave_culling = wave;
        auto const plan = make_frame_plan(frame, {.has_instances = true, .wave_operations = device.capabilities().wave_operations});
        ASSERT_EQ(plan.effective.wave_culling, wave);
        ASSERT_EQ(culling.poll_pipeline(resources, plan, true).state, PipelinePreparation::State::Ready);
        auto check = [&](std::initializer_list<unsigned> missing, std::vector<unsigned> const& expected, float w = .5F) {
            culling.update_missing_groups(std::span(missing.begin(), missing.size()));
            DirectX::XMFLOAT4X4 projection;
            DirectX::XMStoreFloat4x4(&projection, DirectX::XMMatrixIdentity());
            projection._44 = w;
            culling.record(device.begin(), projection, plan.effective);
            device.submit(true);
            EXPECT_EQ(culling.capture_counts(), expected);
        };
        check({}, {1, 1, 0, 1, 1, 0, 1, 0});
        check({0}, {0, 0, 1, 1, 1, 0, 1, 0});
        check({1}, {0, 0, 1, 1, 1, 0, 1, 0});
        check({3}, {0, 0, 0, 0, 0, 1, 1, 0});
        check({2, 6}, {0, 0, 0, 0, 0, 1, 0, 1});
        check({0, 1, 4, 6}, {0, 0, 0, 0, 0, 1, 0, 1});
        check({1}, {0, 0, 0, 0, 0, 1, 0, 1}, 2.F);
        EXPECT_THROW(culling.update_missing_groups(std::array{5U}), std::invalid_argument);
        check({}, {1, 1, 0, 1, 1, 0, 1, 0});
    }
}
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
