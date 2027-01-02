#include "tests/support/environment.h"
#include "editor/document_views.h"
#include "editor/culling_grid.h"
#include "editor/asset_import.h"
#include "editor/diagnostics/diagnostics.h"
#include "editor/workspace.h"
#include "editor/workspace_layout.h"
#include "editor/scene_viewport.h"
#include "engine/platform/window.h"
#include "engine/platform/image.h"
#include "engine/scene/authoring.h"
#include "engine/project/project_authoring_session.h"
#include "engine/core/log.h"
#include "engine/ui/text_layout.h"
#include "engine/renderer/diagnostics/completed_frame.h"

#include <chrono>
#include <thread>
#include <format>
#include <memory>
#include <stdexcept>
#include <vector>

namespace {
// The test runner owns the message loop. A fixture posting WM_QUIT would
// stop the next desktop test from servicing its automation requests.
struct TestWindow final : tajs::platform::Window {
    TestWindow() : Window(nullptr) { set_quit_on_destroy(false); }
    using Window::scene_key_down;
};

struct ThreadKeyboard {
    BYTE keys[256]{};
    bool valid = GetKeyboardState(keys) != FALSE;
    ~ThreadKeyboard() {
        if (valid) {
            SetKeyboardState(keys);
        }
    }
};
} // namespace

TEST(EditorInputDesktop, SculptHoverReceivesModifierChangesWithoutPointerMotion) {
    using namespace tajs;

    TestWindow        window;
    editor::Workspace workspace(window);
    auto              level = std::make_shared<editor::SceneDocumentViewState>();
    level->terrain_sculpt = true;
    workspace.set_document_tabs(
        {
            {.view = 1,
             .document = {scene::DocumentKind::Scene, assets::new_asset_id()},
             .title = L"Terrain",
             .dirty = false,
             .scene_state = level},
        },
        1);
    workspace.resize(1280.F, 720.F);
    std::vector<ui::InputEvent> moves;
    workspace.set_viewport_input([&](ui::InputEvent const& event, ui::Rect) {
        if (event.type == ui::InputType::PointerMove) {
            moves.push_back(event);
        }
        return event.type == ui::InputType::PointerDown ? ui::InputReply::Capture : ui::InputReply::Handled;
    });
    auto const      viewport = workspace.viewport_rect();
    ui::Point const point{viewport.x + viewport.width * .5F, viewport.y + viewport.height * .5F};
    workspace.input({.type = ui::InputType::PointerMove, .position = point});
    workspace.input({.type = ui::InputType::KeyDown, .key = VK_CONTROL, .control = true});
    workspace.input({.type = ui::InputType::KeyUp, .key = VK_CONTROL, .repeat = true});
    ASSERT_EQ(moves.size(), 3U);
    EXPECT_TRUE(moves[1].control);
    EXPECT_FALSE(moves[2].control);
    EXPECT_EQ(moves[1].position, point);
    EXPECT_EQ(moves[2].position, point);

    workspace.input({.type = ui::InputType::PointerDown, .position = point, .button = ui::PointerButton::Left});
    ASSERT_TRUE(workspace.input_captured());
    workspace.input({.type = ui::InputType::KeyDown, .key = VK_SHIFT, .shift = true});
    EXPECT_EQ(moves.size(), 3U);
    workspace.cancel_input();
}

TEST(EditorInputDesktop, TerrainControlsScrollInCompactDocument) {
    using namespace tajs;
    TestWindow        window;
    editor::Workspace workspace(window);
    auto              level = std::make_shared<editor::SceneDocumentViewState>();
    level->terrain_sculpt = true;
    workspace.set_document_tabs({{.view = 1,
                                  .document = {scene::DocumentKind::Scene, assets::new_asset_id()},
                                  .title = L"Terrain",
                                  .dirty = false,
                                  .scene_state = level}},
                                1, true);
    workspace.resize(360.F, 280.F);

    auto const visible_height = [&](std::string_view id) {
        auto const nodes = workspace.semantic_tree().semantics();
        auto const found = std::ranges::find(nodes, id, &ui::SemanticNode::id);
        EXPECT_NE(found, nodes.end());
        return found == nodes.end() ? 0.F : found->bounds.height;
    };
    auto const bottom = [&] {
        return workspace.semantic_tree().perform("viewport.terrain.tools", ui::Action::SetScrollPercent, L"-1 100");
    };
    EXPECT_EQ(visible_height("viewport.terrain.radius"), 0.F);
    ASSERT_TRUE(bottom());
    EXPECT_EQ(visible_height("viewport.terrain.radius"), 21.F);
    EXPECT_EQ(visible_height("viewport.terrain.strength"), 21.F);
    level->terrain_brush.mode = assets::TerrainBrushMode::Flatten;
    workspace.resize(360.F, 279.F);
    ASSERT_TRUE(bottom());
    EXPECT_EQ(visible_height("viewport.terrain.height"), 21.F);
    level->terrain_brush.mode = assets::TerrainBrushMode::Paint;
    level->terrain_brush.paint_channel = assets::TerrainPaintChannel::Roughness;
    workspace.resize(360.F, 278.F);
    ASSERT_TRUE(bottom());
    EXPECT_EQ(visible_height("viewport.terrain.roughness"), 21.F);
}

TEST(EditorInputDesktop, GpuDiagnosticsSeparateTimedStagesFromShaderWork) {
    using namespace tajs;
    TestWindow        window;
    editor::Workspace workspace(window);
    workspace.resize(1280.F, 720.F);
    auto const diagnostics = std::make_shared<editor::DiagnosticsView>();
    diagnostics->page = editor::DiagnosticsPage::Gpu;
    auto frame = std::make_shared<renderer::CompletedRenderFrame>();
    frame->plan = renderer::make_frame_plan({.technique = renderer::Technique::RayTraced, .output = renderer::Output::Lighting},
                                            {.ray_scene = renderer::RaySceneStatus::Populated, .has_instances = true});
    auto const sky = static_cast<unsigned>(renderer::Stage::Sky);
    frame->context.view_id = 1;
    frame->completion_sequence = 3;
    frame->status = frame->gpu.status = tajs::diagnostics::Status::Valid;
    frame->gpu.frequency = 1'000'000;
    frame->gpu.ticks.resize(renderer::stages.size() + 1, 250);
    std::fill_n(frame->gpu.ticks.begin(), sky + 1, 125);
    frame->gpu.ticks.front() = 0;
    frame->submission_id = 42;
    frame->submission.queue_id = 2;
    auto  snapshot = std::make_shared<tajs::diagnostics::Snapshot>();
    auto& submitted = snapshot->events.emplace_back(tajs::diagnostics::make_event(
        tajs::diagnostics::EventKind::GpuPass, tajs::diagnostics::Category::Render, "GPU.Submission.Envelope"));
    submitted.related_id = 42;
    submitted.payload[3] = 2;
    submitted.value = 2;
    diagnostics->live = snapshot;
    frame->timings.available[sky] = true;
    frame->timings.milliseconds[sky] = 0.125;
    auto cached = std::make_shared<renderer::CompletedRenderFrame>(*frame);
    cached->completion_sequence = 1;
    cached->gpu.ticks.back() = 500;
    cached->plan.passes[sky].execute = false;
    cached->timings.available[sky] = false;
    auto detached = std::make_shared<renderer::CompletedRenderFrame>(*cached);
    detached->context.view_id = 2;
    detached->completion_sequence = 2;
    auto previous = std::make_shared<renderer::CompletedRenderFrame>(*frame);
    previous->completion_sequence = 0;
    previous->render_width = 128;
    auto later = std::make_shared<renderer::CompletedRenderFrame>(*frame);
    later->completion_sequence = 4;
    diagnostics->render_frames = {previous, cached, detached, frame, later};
    diagnostics->selected_render = frame;
    workspace.bind_diagnostics(diagnostics);
    if (!workspace.diagnostics_visible())
        workspace.toggle_diagnostics();
    auto const value = [&](std::wstring_view label) -> std::wstring {
        auto const& tree = workspace.semantic_tree();
        for (unsigned i = 0; auto const* name = tree.find(std::format("diagnostics.row.name.{}", i)); ++i) {
            if (name->label == label) {
                auto const* cell = tree.find(std::format("diagnostics.row.value.{}", i));
                return cell ? cell->label : std::wstring{};
            }
        }
        return {};
    };
    frame->workload.detail_pages.routing = {.paged = 7, .dense = 3, .small_meshes = 2, .admission = 1, .terrain = 4, .material = 5};
    frame->workload.detail_pages.pages = 7;
    frame->workload.detail_pages.resident = 4;
    frame->workload.detail_pages.admitted = 5;
    frame->workload.detail_pages.requested = 7;
    frame->workload.detail_pages.degraded = 2;
    frame->workload.detail_pages.partial_pages = 1;
    frame->workload.detail_pages.over_budget = 3;
    frame->workload.detail_pages.preparation = {.page_patch = true, .select_ms = 1.25, .publish_ms = .5};
    workspace.bind_diagnostics(diagnostics);
    EXPECT_EQ(value(L"TajsGeometry sections"), L"7 paged · 3 instanced · 3 source · 9 specialized");
    EXPECT_EQ(value(L"Geometry publication"), L"Page patch · 0.500 ms");
    EXPECT_EQ(value(L"Source fallback"), L"0 cooking · 1 unfunded");
    EXPECT_EQ(value(L"Mesh pages"), L"7 requested · 5 admitted · 4 resident");
    EXPECT_EQ(value(L"Page quality"), L"2 degraded (1 partial) · 3 unfunded");
    auto const original_plan = frame->plan;
    frame->plan =
        renderer::make_frame_plan({.output = renderer::Output::PathReference}, {.ray_scene = renderer::RaySceneStatus::Populated});
    frame->plan.set_reference_cached(true);
    workspace.bind_diagnostics(diagnostics);
    EXPECT_TRUE(value(L"Ray scene readers").empty());
    EXPECT_EQ(value(L"Cached ray dependents"), L"Path Reference");
    renderer::FrameOptions transport;
    transport.path_transport = true;
    frame->plan = renderer::make_frame_plan(transport, {.ray_scene = renderer::RaySceneStatus::Populated, .has_instances = true});
    workspace.bind_diagnostics(diagnostics);
    EXPECT_FALSE(value(L"Path Transport").empty());
    EXPECT_TRUE(value(L"Path Reference").empty());
    auto const integration = static_cast<unsigned>(renderer::Stage::Reference);
    frame->stage_shaders[integration] = "PathGenerate-compressed8.dxil";
    frame->path_kernels = {"PathAdvance-compressed8.dxil"};
    frame->path_bounces = {{2, 45, 10, 1, 2, 1, 0, 31}, {2, 31, 5, 1, 0, 0, 0, 25}, {1, 25, 3, 0, 1, 0, 12, 9}, {1, 9, 1, 0, 0, 0, 0, 0}};
    frame->timings.available[integration] = true;
    frame->timings.milliseconds[integration] = 0.125;
    workspace.bind_diagnostics(diagnostics);
    EXPECT_EQ(value(L"Compute shader"), L"PathGenerate-compressed8.dxil");
    EXPECT_EQ(value(L"Path kernel"), L"PathAdvance-compressed8.dxil");
    EXPECT_EQ(value(L"Bounce 3"), L"25 active / 32 slots · 9 continued · 12 roulette stops");
    frame->path_bounces.clear();
    frame->timings.available[integration] = false;
    frame->timings.milliseconds[integration] = 0;
    frame->stage_shaders[integration].clear();
    frame->path_kernels.clear();
    frame->plan = original_plan;
    frame->workload.detail_pages = {};
    workspace.bind_diagnostics(diagnostics);
    EXPECT_TRUE(value(L"Geometry publication").empty());
    EXPECT_TRUE(value(L"Page quality").empty());
    EXPECT_EQ(value(L"Scene GPU"), L"0.250 ms");
    EXPECT_EQ(value(L"Whole GPU command list"), L"2.000 ms · includes this scene");
    EXPECT_EQ(value(L"Sky and HDR clear"), L"0.125 ms · 50.0%");
    EXPECT_EQ(value(L"Scene elapsed"), L"p50 0.250 · max 0.500 ms · n=2");
    EXPECT_EQ(value(L"GPU history"), L"2 frames · same view, settings and size");
    EXPECT_EQ(value(L"Sun shadow rays"), L"Not recorded");
    EXPECT_EQ(value(L"Local shadow maps"), L"Not required");
    EXPECT_EQ(value(L"Within shader passes"), L"No separate GPU timestamps");
    for (auto label : {L"Material evaluation", L"Texture sampling", L"BRDF evaluation", L"Light iteration", L"Inline local shadow rays"})
        EXPECT_EQ(value(label), L"Surface lighting");
    frame->plan = renderer::make_frame_plan(
        frame->plan.requested, {.ray_scene = renderer::RaySceneStatus::Populated, .has_instances = true, .has_local_shadow_lights = false});
    workspace.bind_diagnostics(diagnostics);
    EXPECT_EQ(value(L"Sun shadow rays"), L"Not recorded");
    EXPECT_TRUE(value(L"Inline local shadow rays").empty());
    frame->plan = renderer::make_frame_plan(
        frame->plan.requested,
        {.ray_scene = renderer::RaySceneStatus::Populated, .has_instances = true, .local_shadow_mask_supported = true});
    auto const mask = static_cast<unsigned>(renderer::Stage::LocalShadowMask);
    frame->stage_shaders[mask] = "VisibilityLocalShadowMask-compressed8.dxil";
    frame->timings.available[mask] = true;
    frame->timings.milliseconds[mask] = 0.125;
    std::fill_n(frame->gpu.ticks.begin(), mask + 1U, 0);
    workspace.bind_diagnostics(diagnostics);
    EXPECT_EQ(value(L"Local shadow rays"), L"0.125 ms · 50.0%");
    EXPECT_EQ(value(L"Pixel shader"), L"VisibilityLocalShadowMask-compressed8.dxil");
    EXPECT_TRUE(value(L"Inline local shadow rays").empty());

    diagnostics->page = editor::DiagnosticsPage::Shaders;
    renderer::FrameOptions ao;
    ao.output = renderer::Output::Occlusion;
    ao.ambient_occlusion = ao.ray_ambient_occlusion = true;
    frame->plan = renderer::make_frame_plan(ao, {.ray_scene = renderer::RaySceneStatus::Populated, .has_instances = true});
    auto& counters = frame->ray_counters;
    counters.instrumented = counters.requested = true;
    counters.status = tajs::diagnostics::Status::Valid;
    diagnostics->shader_stats.variants["AmbientOcclusion.dxil"] = {};
    auto const occlusion = static_cast<unsigned>(renderer::Stage::Occlusion);
    frame->stage_shaders[occlusion] = "RayAmbientOcclusionCounters.dxil";
    for (auto const& other : {detached, later}) {
        other->plan = frame->plan;
        other->stage_shaders[occlusion] = "AmbientOcclusion.dxil";
    }
    workspace.bind_diagnostics(diagnostics);
    EXPECT_EQ(value(L"RayAmbientOcclusionCounters.dxil"), L"Pass selections · 1");
    EXPECT_EQ(value(L"AmbientOcclusion.dxil"), L"Not observed in this history");
    EXPECT_TRUE(value(L"VisibilityLocalShadowMask-compressed8.dxil").empty());
    EXPECT_EQ(value(L"Ray AO sampling"), L"12 rays per eligible pixel · mask 0xfff");
    EXPECT_TRUE(value(L"Visits per query").empty());
    counters.values = {0, 12, 72, 18, 0, 36, 27};
    counters.values[22] = 3;
    workspace.bind_diagnostics(diagnostics);
    EXPECT_EQ(value(L"Visits per query"), L"3.00 TLAS · 2.25 BLAS");
    EXPECT_EQ(value(L"Tests per query"), L"6.00 bounds · 1.50 triangles");
    EXPECT_EQ(value(L"Any-hit blocker rate"), L"25.00%");
    counters.overflow = true;
    workspace.bind_diagnostics(diagnostics);
    EXPECT_TRUE(value(L"Visits per query").empty());
    EXPECT_TRUE(value(L"Any-hit blocker rate").empty());
}

TEST(EditorInputDesktop, GpuDiagnosticsGroupDisjointIntervalsAndPreserveSelection) {
    using namespace tajs;
    TestWindow        window;
    editor::Workspace workspace(window);
    workspace.resize(1280.F, 900.F);
    auto const view = std::make_shared<editor::DiagnosticsView>();
    view->page = editor::DiagnosticsPage::Gpu;
    auto frame = std::make_shared<renderer::CompletedRenderFrame>();
    frame->status = frame->gpu.status = diagnostics::Status::Valid;
    frame->gpu.frequency = 1000;
    frame->gpu.ticks.resize(renderer::stages.size() + 1U);
    auto const add = [&](renderer::Stage stage, unsigned ticks) {
        auto const index = static_cast<unsigned>(stage);
        frame->plan.passes[index].required = frame->plan.passes[index].execute = true;
        frame->timings.available[index] = true;
        frame->timings.milliseconds[index] = static_cast<float>(ticks);
        for (auto i = index + 1U; i < frame->gpu.ticks.size(); ++i)
            frame->gpu.ticks[i] += ticks;
    };
    add(renderer::Stage::Culling, 1);
    add(renderer::Stage::Shadow, 6);
    add(renderer::Stage::DepthPrepass, 3);
    auto const depth = static_cast<unsigned>(renderer::Stage::DepthPrepass);
    auto&      draws = frame->workload.submissions[depth];
    draws.batches = 100;
    draws.indirect = 2;
    draws.candidates = 100;
    auto& compact = frame->workload.submissions[static_cast<unsigned>(renderer::Stage::Culling)];
    frame->workload.submission_counters = true;
    compact.gpu_counts_valid = true;
    compact.gpu_commands = 78;
    compact.rejected = 22;
    auto earlier = std::make_shared<renderer::CompletedRenderFrame>(*frame);
    earlier->plan.passes[depth].execute = false;
    earlier->timings.available[depth] = false;
    frame->completion_sequence = 1;
    view->render_frames = {earlier, frame};
    view->selected_render = frame;
    workspace.bind_diagnostics(view);
    if (!workspace.diagnostics_visible())
        workspace.toggle_diagnostics();
    auto const has = [&](std::wstring_view text) {
        auto const& tree = workspace.semantic_tree();
        for (unsigned i = 0; auto const* cell = tree.find(std::format("diagnostics.row.value.{}", i)); ++i)
            if (cell->label == text)
                return true;
        return false;
    };
    EXPECT_TRUE(has(L"4.000 ms · 40.0%"));
    EXPECT_TRUE(has(L"p50 1.000 · max 4.000 ms · n=2"));
    EXPECT_TRUE(has(L"78 commands · 22 rejected"));
    EXPECT_TRUE(has(L"Includes diagnostic work"));
    EXPECT_TRUE(has(L"100 candidates · 50.0 per call"));
    ASSERT_TRUE(workspace.semantic_tree().perform("diagnostics.toggle.intervals.primary", ui::Action::Activate));
    EXPECT_FALSE(has(L"100 candidates · 50.0 per call"));
    EXPECT_TRUE(has(L"4.000 ms · 40.0%"));
    EXPECT_EQ(view->selected_render, frame);
    ASSERT_TRUE(workspace.semantic_tree().perform("diagnostics.toggle.intervals.primary", ui::Action::Activate));
    EXPECT_TRUE(has(L"100 candidates · 50.0 per call"));
    frame->detailed_gpu = true;
    auto detail = [&](std::string label, unsigned parent, double ms) {
        auto& scope = frame->gpu_details.emplace_back();
        scope.stage = renderer::Stage::Shadow;
        scope.label = std::move(label);
        scope.parent = parent;
        scope.milliseconds = ms;
        scope.valid = true;
    };
    detail("Light", UINT_MAX, 3.);
    detail("Face", 0, 1.125);
    detail("Light", UINT_MAX, 2.);
    detail("Face", 2, 1.875);
    frame->geometry_intervals.push_back({renderer::Stage::Shadow, "Cascade 2", 900, 450, 900, 520, 725});
    workspace.bind_diagnostics(view);
    EXPECT_TRUE(has(L"6.000 ms · 60.0%"));
    EXPECT_FALSE(has(L"p50 1.000 · max 4.000 ms · n=2"));
    EXPECT_TRUE(has(L"1.125 ms"));
    EXPECT_TRUE(has(L"900 triangles · 450 VS invocations"));
    EXPECT_TRUE(has(L"900 in · 520 out"));
    EXPECT_TRUE(has(L"725 invocations"));
    EXPECT_TRUE(has(L"1.875 ms"));
    ASSERT_TRUE(workspace.semantic_tree().perform("diagnostics.toggle.detail.shadow.5:Light:0", ui::Action::Activate));
    EXPECT_FALSE(has(L"1.125 ms"));
    EXPECT_TRUE(has(L"1.875 ms"));
    ASSERT_TRUE(workspace.semantic_tree().perform("diagnostics.toggle.detail.shadow", ui::Action::Activate));
    EXPECT_FALSE(has(L"1.875 ms"));
    EXPECT_FALSE(has(L"900 triangles · 450 VS invocations"));
    frame->geometry_intervals.clear();
    frame->details_truncated = true;
    workspace.bind_diagnostics(view);
    EXPECT_TRUE(has(L"Query limit reached · some intervals omitted"));
    frame->detailed_gpu = frame->details_truncated = false;
    frame->gpu_details.clear();
    earlier->workload.submission_counters = false;
    frame->timings.available[depth] = false;
    workspace.bind_diagnostics(view);
    EXPECT_TRUE(has(L"Incomplete timing"));
    EXPECT_FALSE(has(L"p50 1.000 · max 4.000 ms · n=2"));
    EXPECT_FALSE(has(L"4.000 ms · 40.0%"));
}

TEST(EditorInputDesktop, ViewportIntervalSeparatesPresentationAndOverlappingWaits) {
    using namespace tajs;
    TestWindow        window;
    editor::Workspace workspace(window);
    workspace.resize(1280.F, 720.F);
    auto view = std::make_shared<editor::DiagnosticsView>();
    view->page = editor::DiagnosticsPage::Presentation;
    auto snapshot = std::make_shared<diagnostics::Snapshot>();
    snapshot->clock.frequency = 1000;
    snapshot->captured_at = 130;
    for (unsigned i = 0; i < 3; ++i) {
        auto frame = std::make_shared<renderer::CompletedRenderFrame>();
        frame->status = diagnostics::Status::Valid;
        frame->cpu_frequency = snapshot->clock.frequency;
        frame->cpu_clock_domain = snapshot->clock.domain;
        frame->context.view_id = 7;
        frame->frame_id = frame->completion_sequence = i + 1;
        frame->record_begin_ticks = 100 + 20 * i;
        frame->record_end_ticks = frame->record_begin_ticks + 3;
        view->render_frames.push_back(frame);
    }
    for (unsigned i = 0; i < 3; ++i) {
        auto& frame = snapshot->frames.emplace_back();
        frame.kind = diagnostics::FrameKind::Present;
        frame.id = 10 + i;
        frame.view_id = i == 2 ? 8 : 7;
        frame.scene_image_id = 1;
        frame.reused_image = i != 0;
        frame.begin = 105 + 5 * i;
        frame.end = frame.begin + 2;
    }
    auto& generated = snapshot->events.emplace_back(
        diagnostics::make_event(diagnostics::EventKind::Presentation, diagnostics::Category::Present, "Frame generation outputs"));
    generated.related_id = 10;
    generated.clock_domain = snapshot->clock.domain;
    generated.payload[3] = 3;
    for (auto label : {"Editor recording worker wait", "Editor GPU readiness wait"}) {
        auto& wait =
            snapshot->events.emplace_back(diagnostics::make_event(diagnostics::EventKind::CpuWait, diagnostics::Category::Wait, label));
        wait.clock_domain = snapshot->clock.domain;
        wait.begin = 98;
        wait.end = 106;
    }
    view->live = snapshot;
    workspace.bind_diagnostics(view);
    if (!workspace.diagnostics_visible())
        workspace.toggle_diagnostics();
    auto const has = [&](std::wstring_view label) {
        auto const& tree = workspace.semantic_tree();
        for (unsigned i = 0; auto const* cell = tree.find(std::format("diagnostics.row.value.{}", i)); ++i)
            if (cell->label == label)
                return true;
        return false;
    };
    EXPECT_TRUE(has(L"20.000 ms · frames 1 → 2"));
    EXPECT_TRUE(has(L"1 fresh · 1 reused · 3 generated outputs"));
    EXPECT_TRUE(has(L"6.000 ms · process-wide, can overlap recording"));
    EXPECT_TRUE(has(L"4.000 ms"));
    EXPECT_TRUE(has(L"11.000 ms"));
    ASSERT_TRUE(workspace.semantic_tree().perform("diagnostics.toggle.viewport.interval", ui::Action::Activate));
    EXPECT_FALSE(has(L"11.000 ms"));
}

TEST(EditorInputDesktop, CpuDiagnosticsCountNestedWaitOnlyOncePerThread) {
    using namespace tajs;
    TestWindow        window;
    editor::Workspace workspace(window);
    workspace.resize(1280.F, 720.F);
    auto view = std::make_shared<editor::DiagnosticsView>();
    view->page = editor::DiagnosticsPage::Cpu;
    auto       snapshot = std::make_shared<diagnostics::Snapshot>();
    auto const frequency = diagnostics::clock_provider().frequency;
    for (auto kind : {diagnostics::EventKind::CpuWait, diagnostics::EventKind::CpuSpan}) {
        auto& event = snapshot->events.emplace_back(diagnostics::make_event(kind, diagnostics::Category::Render, "Work"));
        event.thread = 42;
        event.begin = kind == diagnostics::EventKind::CpuWait ? frequency : 0;
        event.end = 2 * frequency;
    }
    view->live = snapshot;
    workspace.bind_diagnostics(view);
    if (!workspace.diagnostics_visible())
        workspace.toggle_diagnostics();
    auto const* summary = workspace.semantic_tree().find("diagnostics.row.value.1");
    ASSERT_NE(summary, nullptr);
    EXPECT_EQ(summary->label, L"2000.000 ms covered · 1000.000 ms waiting · 2 calls");
    ASSERT_TRUE(workspace.semantic_tree().perform("diagnostics.toggle.thread.42", ui::Action::Activate));
    EXPECT_TRUE(view->collapsed_groups.contains("thread.42"));
}

TEST(EditorInputDesktop, ViewportWarningsStackAndLogOnChange) {
    using namespace tajs;
    TestWindow        window;
    editor::Workspace workspace(window);
    workspace.resize(1280.F, 720.F);
    workspace.set_document_tabs({{.view = 1,
                                  .document = {scene::DocumentKind::Scene, assets::new_asset_id()},
                                  .title = L"Scene",
                                  .dirty = false,
                                  .scene_state = std::make_shared<editor::SceneDocumentViewState>()}},
                                1);
    auto completed = std::make_shared<renderer::CompletedRenderFrame>();
    completed->plan.output_producer.effective = renderer::FrameProvider::SurfaceLighting;
    completed->plan.primary.fallback = renderer::FrameFallback::VisibilityBudget;
    completed->plan.reconstruction.fallback = renderer::FrameFallback::PathUpscaling;
    completed->frame_id = 7359;
    core::enable_log_history();
    auto const initial = core::read_log_history(0);
    auto const cursor = initial ? initial->sequence : 0U;
    workspace.set_completed_frame(completed);
    for (float const sys_scale : {1.0F, 1.5F}) {
        ui::set_system_text_scale_override_for_testing(sys_scale);
        struct ResetScale {
            ~ResetScale() { ui::set_system_text_scale_override_for_testing(std::nullopt); }
        } guard;
        for (float width : {1280.F, 1000.F, 640.F}) {
            workspace.resize(width, 720.F);
            auto const& tree = workspace.semantic_tree();
            auto const* first = tree.find("viewport.fallback");
            auto const* second = tree.find("viewport.fallback.1");
            ASSERT_NE(first, nullptr);
            ASSERT_NE(second, nullptr);
            EXPECT_EQ(first->label, renderer::fallback_label(completed->plan.primary.fallback));
            EXPECT_EQ(second->label, renderer::fallback_label(completed->plan.reconstruction.fallback));
            EXPECT_GT(second->bounds.y, first->bounds.bottom());
            EXPECT_GT(second->bounds.height, 30.F);
            EXPECT_LE(second->bounds.bottom(), 720.F);
            auto const commands = workspace.draw_list().commands();
            for (auto const* chip : {first, second}) {
                auto const it = std::ranges::find(commands, chip->label, &ui::DrawCommand::text);
                ASSERT_NE(it, commands.end());
                EXPECT_EQ(it->text_request.overflow, ui::TextOverflow::Wrap);
                ASSERT_TRUE(it->text_request.style);
                EXPECT_GE(it->clip.width, it->bounds.width);
                EXPECT_GE(it->clip.height,
                          ui::measure_text(it->text, it->bounds.width, it->text_request.style, ui::TextOverflow::Wrap).height);
            }
        }
    }
    auto next = std::make_shared<renderer::CompletedRenderFrame>(*completed);
    next->record_begin_ns = 1'000'000;
    workspace.set_completed_frame(next);
    auto const log = core::read_log_history(cursor);
    ASSERT_TRUE(log);
    EXPECT_EQ(std::ranges::count_if(log->records,
                                    [](auto const& r) {
                                        return r.level == core::LogLevel::Warning && r.subsystem == "renderer" &&
                                               r.message.contains("frame 7359");
                                    }),
              2);
    auto one = std::make_shared<renderer::CompletedRenderFrame>(*next);
    one->record_begin_ns += 1'000'000;
    one->plan.primary.fallback = renderer::FrameFallback::None;
    workspace.set_completed_frame(one);
    ASSERT_NE(workspace.semantic_tree().find("viewport.fallback"), nullptr);
    EXPECT_EQ(workspace.semantic_tree().find("viewport.fallback.1"), nullptr);
    auto clear = std::make_shared<renderer::CompletedRenderFrame>(*one);
    clear->record_begin_ns += 1'000'000;
    clear->plan.reconstruction.fallback = renderer::FrameFallback::None;
    workspace.set_completed_frame(clear);
    EXPECT_EQ(workspace.semantic_tree().find("viewport.fallback"), nullptr);
    auto pressure = std::make_shared<renderer::CompletedRenderFrame>(*clear);
    pressure->workload.material_mips.streamed = 2;
    pressure->workload.material_mips.memory_pressure = true;
    pressure->workload.material_mips.pressure_reduced = 1;
    workspace.set_completed_frame(pressure);
    auto const* warning = workspace.semantic_tree().find("viewport.fallback");
    ASSERT_NE(warning, nullptr);
    EXPECT_TRUE(warning->label.contains(L"Reduced texture detail"));
    workspace.set_completed_frame(clear);
    EXPECT_EQ(workspace.semantic_tree().find("viewport.fallback"), nullptr);
}

TEST(EditorInputDesktop, TimingHudUsesVisibleRowsEvenWithoutNewFrames) {
    using namespace tajs;
    TestWindow        window;
    editor::Workspace workspace(window);
    workspace.resize(1280.F, 720.F);
    auto const level = std::make_shared<editor::SceneDocumentViewState>();
    workspace.set_document_tabs({{.view = 1,
                                  .document = {scene::DocumentKind::Scene, assets::new_asset_id()},
                                  .title = L"Scene",
                                  .dirty = false,
                                  .scene_state = level}},
                                1);
    auto const diagnostics = std::make_shared<editor::DiagnosticsView>();
    workspace.bind_diagnostics(diagnostics);
    auto const find = [&](auto id) { return workspace.semantic_tree().find(id); };
    EXPECT_EQ(find("viewport.metrics"), nullptr);

    auto completed = std::make_shared<renderer::CompletedRenderFrame>();
    completed->plan.output_producer.effective = renderer::FrameProvider::SurfaceLighting;
    // The full scene spans 4 ms even if only one active interval is shown.
    completed->timings.milliseconds.front() = 1.F;
    completed->status = completed->gpu.status = tajs::diagnostics::Status::Valid;
    completed->gpu.frequency = 1'000;
    completed->gpu.ticks.resize(renderer::stages.size() + 1, 4);
    completed->gpu.ticks.front() = 0;
    completed->viewport_seconds = 1.0 / 60.0;
    workspace.set_completed_frame(completed);
    ASSERT_NE(find("viewport.metrics"), nullptr);
    EXPECT_EQ(find("viewport.metrics")->bounds.height, 43.F);
    ASSERT_NE(find("viewport.timing"), nullptr);
    ASSERT_NE(find("viewport.gpu_timing"), nullptr);
    EXPECT_EQ(find("viewport.timing")->label, L"FPS 60  ·  16.67 ms");
    EXPECT_EQ(find("viewport.gpu_timing")->label, L"Scene GPU 4.00 ms");

    // A transient gap in the timing stream must not shift the readouts.
    // The following readout must stay in the same row while timings recover.
    auto warmup = std::make_shared<renderer::CompletedRenderFrame>(*completed);
    warmup->record_begin_ns = 16'000'000;
    ++warmup->render_settings_identity;
    warmup->viewport_seconds = 0;
    warmup->gpu.status = tajs::diagnostics::Status::Pending;
    workspace.set_completed_frame(warmup);
    EXPECT_EQ(find("viewport.timing")->label, L"FPS 60  ·  16.67 ms");
    EXPECT_EQ(find("viewport.gpu_timing")->label, L"Scene GPU 4.00 ms");
    auto missing = std::make_shared<renderer::CompletedRenderFrame>(*warmup);
    missing->record_begin_ns = 250'000'000;
    workspace.set_completed_frame(missing);
    EXPECT_EQ(find("viewport.timing")->label, L"FPS —");
    EXPECT_EQ(find("viewport.gpu_timing")->label, L"Scene GPU —");
    EXPECT_EQ(find("viewport.metrics")->bounds.height, 43.F);
    auto recovered = std::make_shared<renderer::CompletedRenderFrame>(*completed);
    recovered->record_begin_ns = 260'000'000;
    recovered->viewport_seconds = 1.0 / 30.0;
    workspace.set_completed_frame(recovered);
    EXPECT_EQ(find("viewport.timing")->label, L"FPS 30  ·  33.33 ms");
    EXPECT_EQ(find("viewport.gpu_timing")->label, L"Scene GPU 4.00 ms");

    auto apply_diagnostics = [&] {
        ++diagnostics->revision;
        workspace.refresh_diagnostics();
    };
    diagnostics->settings.show_hud = false;
    apply_diagnostics();
    EXPECT_EQ(find("viewport.metrics"), nullptr);
    EXPECT_EQ(find("viewport.timing"), nullptr);
    EXPECT_EQ(find("viewport.gpu_timing"), nullptr);

    diagnostics->settings.show_hud = true;
    diagnostics->settings.enabled = false;
    apply_diagnostics();
    ASSERT_NE(find("viewport.metrics"), nullptr);
    EXPECT_EQ(find("viewport.metrics")->bounds.height, 26.F);
    EXPECT_NE(find("viewport.timing"), nullptr);
    EXPECT_EQ(find("viewport.gpu_timing"), nullptr);

    diagnostics->settings.enabled = true;
    apply_diagnostics();
    editor::EditorPreferences preferences;
    preferences.gpu_timings = false;
    workspace.set_view(L"Scene", L"Project", false, editor::TransformTool::Select, {}, preferences, true);
    ASSERT_NE(find("viewport.metrics"), nullptr);
    EXPECT_EQ(find("viewport.metrics")->bounds.height, 26.F);
    EXPECT_EQ(find("viewport.gpu_timing"), nullptr);
    workspace.set_completed_frame(nullptr);
    EXPECT_EQ(find("viewport.metrics"), nullptr);

    renderer::FrameOptions path;
    path.path_transport = true;
    workspace.set_view(L"Scene", L"Project", false, editor::TransformTool::Select, path, preferences, true);
    auto preview = std::make_shared<renderer::CompletedRenderFrame>(*completed);
    preview->plan = renderer::make_frame_plan(path, {.ray_scene = renderer::RaySceneStatus::Populated, .has_instances = true});
    workspace.set_completed_frame(preview);
    ASSERT_NE(find("viewport.samples"), nullptr);
    auto next = std::make_shared<renderer::CompletedRenderFrame>(*preview);
    next->record_begin_ns += 250'000'000;
    next->path_samples_total = 5;
    workspace.set_completed_frame(next);
    EXPECT_EQ(find("viewport.samples")->label, L"Path Transport · 5 spp");
    // A canceled pick can complete between the next click and its own
    // recording. Even the same view and pixel must not accept that sample.
    auto& inspector = level->path_inspector;
    auto  activate = [&] { return workspace.semantic_tree().perform("viewport.inspect", ui::Action::Activate); };
    ASSERT_TRUE(activate());
    ASSERT_TRUE(inspector.armed);
    inspector.pick(.25F, .5F);
    inspector.pending->frame_id = 71;
    ASSERT_TRUE(activate());
    EXPECT_FALSE(inspector.active());
    ASSERT_TRUE(activate());
    inspector.pick(.25F, .5F);
    auto stale = std::make_shared<renderer::CompletedRenderFrame>(*next);
    stale->frame_id = 71;
    stale->plan.effective.path_pixel = std::array{8U, 16U};
    stale->path_inspection.emplace().pixel = *stale->plan.effective.path_pixel;
    inspector.complete(stale);
    EXPECT_FALSE(inspector.pinned);
    ASSERT_TRUE(inspector.pending);
    inspector.pending->frame_id = 72;
    inspector.complete(stale);
    EXPECT_FALSE(inspector.pinned);
    auto accepted = std::make_shared<renderer::CompletedRenderFrame>(*stale);
    accepted->frame_id = 72;
    inspector.complete(accepted);
    workspace.set_completed_frame(accepted);
    EXPECT_TRUE(find("viewport.inspection.pixel"));
    inspector.complete(next);
    EXPECT_EQ(inspector.pinned, accepted);
    ASSERT_TRUE(activate());
    EXPECT_FALSE(inspector.active());
}

TEST(EditorInputDesktop, FailedPreferencePublicationRetainsDraft) {
    using namespace tajs;
    TestWindow        window;
    editor::Workspace workspace(window);
    workspace.resize(1280.F, 720.F);
    auto const draft = editor::Workspace::create_preferences_view({}, [] {});
    workspace.bind_preferences(draft);
    workspace.set_document_tabs({{.view = 1, .document = {scene::DocumentKind::ProjectSettings, {}}, .title = L"Settings", .dirty = false}},
                                1);
    ASSERT_TRUE(workspace.semantic_tree().perform("prefs.speed.value", ui::Action::SetValue, L"7.25"));
    ASSERT_TRUE(editor::Workspace::preferences_dirty(*draft));
    EXPECT_FALSE(editor::Workspace::apply_preferences_draft(
        *draft, [](editor::EditorPreferences const&) { throw std::runtime_error("Failed to save preferences"); }));
    workspace.set_document_tabs({}, 0);
    workspace.set_document_tabs({{.view = 2, .document = {scene::DocumentKind::ProjectSettings, {}}, .title = L"Settings", .dirty = false}},
                                2);
    auto const* field = workspace.semantic_tree().find("prefs.speed.value");
    ASSERT_NE(field, nullptr);
    EXPECT_EQ(field->value, L"7.25");
    EXPECT_TRUE(editor::Workspace::preferences_dirty(*draft));
    ASSERT_TRUE(editor::Workspace::apply_preferences_draft(
        *draft, [](editor::EditorPreferences const& applied) { EXPECT_EQ(applied.camera_speed_mps, 7.25F); }));
    EXPECT_FALSE(editor::Workspace::preferences_dirty(*draft));
}

TEST(EditorInputDesktop, ImportOffersSourceAndDestinationWithoutStorageChoices) {
    using namespace tajs;
    TestWindow        window;
    editor::Workspace workspace(window);
    workspace.resize(960.F, 640.F);
    workspace.show_import({}, {}, {});
    auto check = [&] {
        auto& tree = workspace.semantic_tree();
        EXPECT_NE(tree.find("import.source.browse"), nullptr);
        EXPECT_EQ(tree.find("import.mode"), nullptr);
        EXPECT_EQ(tree.find("import.replay"), nullptr);
    };
    check();
    EXPECT_EQ(workspace.semantic_tree().find("import.destination.browse"), nullptr);
    workspace.set_view(L"Scene", L"Project", false, editor::TransformTool::Select, {}, {}, true);
    check();
    EXPECT_NE(workspace.semantic_tree().find("import.destination.browse"), nullptr);
}

TEST(EditorInputDesktop, NarrowDetachedSettingsSearchBothScopes) {
    using namespace tajs;
    TestWindow        window;
    editor::Workspace workspace(window);
    workspace.resize(390.F, 520.F);
    workspace.set_view(L"Scene", L"Project", false, editor::TransformTool::Select, {}, {}, true);
    auto const draft = editor::Workspace::create_preferences_view({}, [] {});
    workspace.bind_preferences(draft);
    auto                state = std::make_shared<editor::ProjectSettingsViewState>();
    editor::DocumentTab tab{.view = 1,
                            .document = {scene::DocumentKind::ProjectSettings, {}},
                            .title = L"Settings",
                            .dirty = false,
                            .project_settings_state = state,
                            .project_settings = std::make_shared<scene::ProjectRenderSettings>()};
    workspace.set_document_tabs({tab}, 1, true);
    auto check = [&](std::string const& id) {
        auto const* item = workspace.semantic_tree().find(id);
        ASSERT_NE(item, nullptr) << id;
        EXPECT_GT(item->visible_bounds.width, 0) << id;
        EXPECT_LE(item->bounds.right(), 390.F) << id;
    };
    ASSERT_TRUE(workspace.semantic_tree().perform("settings.editor.search", ui::Action::SetValue, L"camera_speed_mps"));
    check("prefs.speed.value");
    EXPECT_EQ(workspace.semantic_tree().find("prefs.vsync.value"), nullptr);
    ASSERT_TRUE(workspace.semantic_tree().perform("settings.editor.search", ui::Action::SetValue, L"Mesh pages priority"));
    check("prefs.gpu_memory.mesh_pages.priority.value");
    EXPECT_EQ(workspace.semantic_tree().find("prefs.gpu_memory.materials.priority.value"), nullptr);
    ASSERT_TRUE(workspace.semantic_tree().perform("prefs.gpu_memory.mesh_pages.priority.value", ui::Action::SetValue, L"7"));
    ASSERT_TRUE(editor::Workspace::apply_preferences_draft(*draft, [](editor::EditorPreferences const& applied) {
        auto const policy = applied.residency_policy();
        EXPECT_EQ(policy.budgets[static_cast<std::size_t>(graphics::MemorySubsystem::MeshPages)].priority, 7U);
        EXPECT_EQ(policy.budgets[static_cast<std::size_t>(graphics::MemorySubsystem::Materials)].priority, 0U);
    }));
    state->project_selected = true;
    workspace.refresh_settings();
    ASSERT_TRUE(workspace.semantic_tree().perform("project.settings.search", ui::Action::SetValue, L"path_sample_limit"));
    check("project.render.path_sample_limit.value");
    ASSERT_TRUE(workspace.semantic_tree().perform("project.settings.search", ui::Action::SetValue, L"hardware ray tracing"));
    check("project.render.primary_visibility.value");
    check("project.render.hardware_ray_tracing.value");
    EXPECT_FALSE(workspace.semantic_tree().perform("project.render.hardware_ray_tracing.value", ui::Action::Toggle));
    EXPECT_FALSE(workspace.semantic_tree().perform("project.render.hardware_ray_tracing.value", ui::Action::Activate));
    ASSERT_TRUE(workspace.semantic_tree().perform("project.settings.search", ui::Action::SetValue, L"gpu_timestamps"));
    check("project.diagnostics.gpu_timestamps.value");
    ASSERT_TRUE(workspace.semantic_tree().perform("project.settings.search", ui::Action::SetValue, L"Contact-hardening maps"));
    check("project.render.shadows_enabled.value");
    check("project.render.shadow_method.value");
    check("project.render.shadow_filter.value");
    EXPECT_EQ(workspace.semantic_tree().find("project.render.primary_visibility.value"), nullptr);
    ASSERT_TRUE(workspace.semantic_tree().perform("project.settings.search", ui::Action::SetValue, L"specular_indirect"));
    check("project.render.specular_indirect_enabled.value");
    check("project.render.specular_indirect.value");
    EXPECT_EQ(workspace.semantic_tree().find("project.render.shadows_enabled.value"), nullptr);
    ASSERT_TRUE(workspace.semantic_tree().perform("project.settings.search", ui::Action::SetValue, L"reflection_range_m"));
    check("project.render.specular_indirect_enabled.value");
    check("project.render.reflection_range_m.value");
    ASSERT_TRUE(workspace.semantic_tree().perform("project.settings.search", ui::Action::SetValue, L"fsr_sharpness"));
    check("project.render.reconstruction_enabled.value");
    check("project.render.fsr_sharpening_enabled.value");
    check("project.render.fsr_sharpness.value");
}

TEST(EditorInputDesktop, RenderSettingsRetainInactiveChoicesAcrossFiltersAndResize) {
    using namespace tajs;
    TestWindow        window;
    editor::Workspace workspace(window);
    workspace.resize(390.F, 520.F);
    workspace.set_view(L"Scene", L"Project", false, editor::TransformTool::Select, {}, {}, true);
    auto state = std::make_shared<editor::ProjectSettingsViewState>();
    auto settings = std::make_shared<scene::ProjectRenderSettings>();
    settings->values.specular_indirect = scene::SpecularIndirect::RayTraced;
    settings->values.reflection_range = 42.F;
    settings->values.lighting_transport = scene::LightingTransport::Path;
    state->project_selected = true;
    workspace.set_document_tabs({{.view = 1,
                                  .document = {scene::DocumentKind::ProjectSettings, {}},
                                  .title = L"Settings",
                                  .dirty = false,
                                  .project_settings_state = state,
                                  .project_settings = settings}},
                                1, true);
    auto const find = [&](auto id) { return workspace.semantic_tree().find(id); };
    ASSERT_TRUE(workspace.semantic_tree().perform("project.settings.category", ui::Action::Activate));
    ASSERT_TRUE(workspace.semantic_tree().perform("project.settings.category.3", ui::Action::Activate));
    ASSERT_NE(find("project.render.specular_indirect_enabled.value"), nullptr);
    EXPECT_EQ(find("project.render.specular_indirect_enabled.value")->value, L"On");
    EXPECT_EQ(find("project.render.specular_indirect_enabled.inactive"), nullptr);
    ASSERT_TRUE(workspace.semantic_tree().perform("project.settings.modified", ui::Action::Toggle));
    EXPECT_EQ(find("project.render.specular_indirect_enabled.value"), nullptr);
    auto const* note = find("project.render.specular_indirect.inactive");
    auto const* distance = find("project.render.reflection_range_m.value");
    ASSERT_NE(note, nullptr);
    ASSERT_NE(distance, nullptr);
    auto const* method = find("project.render.specular_indirect.value");
    auto const* title = find("project.render.specular_indirect.label");
    ASSERT_NE(method, nullptr);
    ASSERT_NE(title, nullptr);
    EXPECT_TRUE(method->enabled);
    EXPECT_EQ(method->label, L"Ray Tracing");
    EXPECT_NE(method->semantics.help.find(note->label), std::wstring::npos);
    EXPECT_NE(distance->semantics.help.find(L"Inactive"), std::wstring::npos);
    EXPECT_GT(note->visible_bounds.height, 0.F);
    EXPECT_LE(note->bounds.bottom(), title->bounds.y);
    EXPECT_LE(method->bounds.bottom(), distance->bounds.y);
    // Short method names can fit beside the label at this width.
    EXPECT_TRUE(title->bounds.bottom() <= method->bounds.y || title->bounds.right() <= method->bounds.x);
    EXPECT_EQ(method->visible_bounds.width, method->bounds.width);
    EXPECT_NE(find("project.render.specular_indirect.reset"), nullptr);

    settings->values.lighting_transport = scene::LightingTransport::Composable;
    workspace.refresh_settings();
    EXPECT_EQ(find("project.render.reflection_range_m.inactive"), nullptr);
    EXPECT_EQ(find("project.render.specular_indirect.inactive"), nullptr);
    ASSERT_NE(find("project.render.specular_indirect.value"), nullptr);
    EXPECT_EQ(find("project.render.specular_indirect.value")->label, L"Ray Tracing");
    EXPECT_EQ(find("project.render.specular_indirect.fallback"), nullptr);
    workspace.set_quality_preview(renderer::FrameAvailability{.has_instances = true});
    auto const* fallback = find("project.render.specular_indirect.fallback");
    ASSERT_NE(fallback, nullptr);
    EXPECT_NE(fallback->label.find(L"Ray scene is unavailable"), std::wstring::npos);
    EXPECT_NE(find("project.render.specular_indirect.value")->semantics.help.find(fallback->label), std::wstring::npos);
    EXPECT_EQ(find("project.render.specular_indirect.value")->label, L"Ray Tracing");
    workspace.set_quality_preview(renderer::FrameAvailability{.ray_scene = renderer::RaySceneStatus::Populated, .has_instances = true});
    EXPECT_EQ(find("project.render.specular_indirect.fallback"), nullptr);
    settings->values.specular_indirect_enabled = false;
    workspace.refresh_settings();
    ASSERT_NE(find("project.render.specular_indirect_enabled.value"), nullptr);
    EXPECT_EQ(find("project.render.specular_indirect_enabled.value")->value, L"Off");
    ASSERT_NE(find("project.render.specular_indirect.value"), nullptr);
    EXPECT_EQ(find("project.render.specular_indirect.value")->label, L"Ray Tracing");
    EXPECT_NE(find("project.render.specular_indirect.inactive"), nullptr);
    ASSERT_NE(find("project.render.reflection_range_m.value"), nullptr);
    EXPECT_NE(find("project.render.reflection_range_m.value")->semantics.help.find(L"Inactive"), std::wstring::npos);
    ASSERT_TRUE(workspace.semantic_tree().perform("project.render.specular_indirect.value", ui::Action::Activate));
    EXPECT_EQ(find("project.render.specular_indirect.choice.off"), nullptr);
    ASSERT_TRUE(workspace.semantic_tree().perform("project.render.specular_indirect.choice.ray_traced", ui::Action::Activate));
    workspace.resize(900.F, 330.F);
    EXPECT_EQ(find("project.settings.category"), nullptr);
    ASSERT_TRUE(workspace.semantic_tree().perform("project.settings.group.10", ui::Action::ScrollIntoView));
    ASSERT_NE(find("project.settings.group.10"), nullptr);
    EXPECT_GT(find("project.settings.group.10")->visible_bounds.height, 0.F);
    ASSERT_TRUE(workspace.semantic_tree().perform("project.settings.group.10", ui::Action::Activate));
    EXPECT_NE(find("project.settings.empty"), nullptr);
    ASSERT_TRUE(workspace.semantic_tree().perform("project.settings.modified", ui::Action::Toggle));
    EXPECT_NE(find("project.render.camera_near_m.value"), nullptr);
    EXPECT_EQ(find("project.render.specular_indirect.value"), nullptr);

    auto const lighting = std::format("project.settings.group.{}", static_cast<unsigned>(scene::RenderSettingGroup::Lighting));
    ASSERT_TRUE(workspace.semantic_tree().perform(lighting, ui::Action::ScrollIntoView));
    ASSERT_TRUE(workspace.semantic_tree().perform(lighting, ui::Action::Activate));
    for (auto key : {"surface_emission", "direct_diffuse", "direct_specular", "environment_lighting", "visible_background", "transmission",
                     "participating_media"}) {
        SCOPED_TRACE(key);
        auto const id = std::format("project.render.{}", key);
        ASSERT_NE(find(id + ".value"), nullptr);
        EXPECT_TRUE(find(id + ".value")->enabled);
        EXPECT_EQ(find(id + ".inactive"), nullptr);
    }
}

TEST(EditorInputDesktop, QualityPreviewUsesThePublishedLayoutAndExplainsFallbacks) {
    using namespace tajs;
    TestWindow        window;
    editor::Workspace workspace(window);
    workspace.resize(980.F, 800.F);
    workspace.set_view(L"Scene", L"Project", false, editor::TransformTool::Select, {}, {}, true);
    auto state = std::make_shared<editor::ProjectSettingsViewState>();
    state->project_selected = true;
    state->group = static_cast<std::size_t>(scene::RenderSettingGroup::Quality);
    auto settings = std::make_shared<scene::ProjectRenderSettings>();
    settings->values = scene::decode_render_settings(
        R"({"geometry_detail":"low","static_mesh_lod_enabled":true,"mesh_paging_enabled":true,"shadow_updates":"balanced",
            "indirect_work":"high","shadow_method":"ray_traced","diffuse_indirect":"probes","ray_traversal":"compressed8"})");
    renderer::FrameAvailability const pending{.has_instances = true, .ray_build = {.traversal = scene::RayTraversalMethod::Binary}};
    workspace.set_quality_preview(pending);
    auto show = [&] {
        workspace.set_document_tabs({{.view = 1,
                                      .document = {scene::DocumentKind::ProjectSettings, {}},
                                      .title = L"Settings",
                                      .dirty = false,
                                      .project_settings_state = state,
                                      .project_settings = settings}},
                                    1, true);
    };
    auto check = [&](std::string const& id, std::wstring_view part) {
        SCOPED_TRACE(id);
        auto const* text = workspace.semantic_tree().find("project.quality." + id);
        ASSERT_NE(text, nullptr);
        EXPECT_NE(text->label.find(part), std::wstring::npos) << text->label;
    };
    show();
    check("limits", L"8192 KiB");
    check("limits", L"8 shadow views/frame");
    check("limits", L"Probes off");
    check("layout", L"Binary");
    check("providers", L"Hard shadows");
    check("fallback", L"Ray scene is unavailable");
    check("fallback", L"published ray scene");
    check("fallback", L"Wave operations are unavailable");
    workspace.set_quality_preview(renderer::FrameAvailability{.ray_scene = renderer::RaySceneStatus::Populated,
                                                              .has_instances = true,
                                                              .ray_build = settings->values.ray_build(),
                                                              .wave_operations = true});
    workspace.set_completed_frame(nullptr);
    check("limits", L"256 probes/frame");
    check("providers", L"Ray-traced shadows");
    if (auto const* reason = workspace.semantic_tree().find("project.quality.fallback")) {
        EXPECT_EQ(reason->label.find(L"Ray scene is unavailable"), std::wstring::npos);
        EXPECT_EQ(reason->label.find(L"published ray scene"), std::wstring::npos);
        EXPECT_EQ(reason->label.find(L"Wave operations are unavailable"), std::wstring::npos);
    }
    workspace.set_quality_preview(std::nullopt);
    check("providers", L"Render a view");
    EXPECT_EQ(workspace.semantic_tree().find("project.quality.layout"), nullptr);
    workspace.set_quality_preview(pending);
    check("fallback", L"Ray scene is unavailable");
    settings = std::make_shared<scene::ProjectRenderSettings>(*settings);
    settings->values.lighting_transport = scene::LightingTransport::Path;
    settings->values.reconstruction_enabled = true;
    settings->values.reconstruction_method = scene::ReconstructionMethod::Fsr;
    settings->values.frame_generation = true;
    show();
    check("fallback", L"Path transport lacks temporal reconstruction inputs");
    check("limits", L"No map updates");
    EXPECT_EQ(settings->values.ray_traversal, scene::RayTraversalMethod::Compressed8);
}

TEST(EditorInputDesktop, CompactSettingsKeepTheLastRenderAndDiagnosticsFieldsReachable) {
    using namespace tajs;
    TestWindow        window;
    editor::Workspace workspace(window);
    workspace.set_view(L"Scene", L"Project", false, editor::TransformTool::Select, {}, {}, true);
    auto const reveal = [&](std::string_view id) {
        SCOPED_TRACE(id);
        ASSERT_TRUE(workspace.semantic_tree().perform(id, ui::Action::ScrollIntoView));
        auto const* item = workspace.semantic_tree().find(id);
        ASSERT_NE(item, nullptr);
        EXPECT_GT(item->visible_bounds.width, 0.F);
        EXPECT_GT(item->visible_bounds.height, 0.F);
        EXPECT_FLOAT_EQ(item->visible_bounds.height, item->bounds.height);
    };
    for (auto panel : {editor::DockPanel::Content, editor::DockPanel::OutputLog, editor::DockPanel::Diagnostics}) {
        SCOPED_TRACE(static_cast<unsigned>(panel));
        editor::WorkspacePreferences layout;
        editor::select_dock_panel(layout, panel, editor::DockSide::Bottom);
        workspace.restore_layout(layout);
        auto state = std::make_shared<editor::ProjectSettingsViewState>();
        state->project_selected = true;
        std::vector<editor::DocumentTab> const tabs{{.view = 1,
                                                     .document = {scene::DocumentKind::Scene, assets::new_asset_id()},
                                                     .title = L"Scene",
                                                     .dirty = false,
                                                     .scene_state = std::make_shared<editor::SceneDocumentViewState>()},
                                                    {.view = 2,
                                                     .document = {scene::DocumentKind::ProjectSettings, {}},
                                                     .title = L"Settings",
                                                     .dirty = false,
                                                     .project_settings_state = state,
                                                     .project_settings = std::make_shared<scene::ProjectRenderSettings>()}};
        workspace.resize(640.F, 440.F);
        workspace.set_document_tabs(tabs, 2);
        EXPECT_EQ(workspace.semantic_tree().find("dock.splitter.2"), nullptr);
        reveal("project.settings.group.9");
        ASSERT_TRUE(workspace.semantic_tree().perform("project.settings.group.9", ui::Action::Activate));
        EXPECT_NE(workspace.semantic_tree().find("project.render.ray_build_method.inactive"), nullptr);
        EXPECT_EQ(workspace.semantic_tree().find("project.render.descriptor_binding.value"), nullptr);

        ASSERT_TRUE(workspace.semantic_tree().perform("project.settings.diagnostics", ui::Action::Activate));
        reveal("project.diagnostics.group.5");
        ASSERT_TRUE(workspace.semantic_tree().perform("project.diagnostics.group.5", ui::Action::Activate));
        reveal("project.diagnostics.gpu_budget_ms.value");
        EXPECT_EQ(workspace.layout_preferences(), layout);

        workspace.resize(640.F, 850.F);
        EXPECT_NE(workspace.semantic_tree().find("dock.splitter.2"), nullptr);
        workspace.resize(640.F, 440.F);
        workspace.set_document_tabs(tabs, 1);
        EXPECT_NE(workspace.semantic_tree().find("dock.splitter.2"), nullptr);
        EXPECT_EQ(workspace.diagnostics_visible(), panel == editor::DockPanel::Diagnostics);
        EXPECT_EQ(workspace.layout_preferences(), layout);
    }
}

TEST(EditorInputDesktop, ViewportRoutesBothWheelsAndMiddleDrag) {
    using namespace tajs;
    TestWindow        window;
    editor::Workspace workspace(window);
    auto              level = std::make_shared<editor::SceneDocumentViewState>();
    workspace.set_document_tabs({{.view = 1,
                                  .document = {scene::DocumentKind::Scene, assets::new_asset_id()},
                                  .title = L"Scene",
                                  .dirty = false,
                                  .scene_state = level}},
                                1);
    workspace.resize(1280.F, 720.F);
    auto const      r = workspace.viewport_rect();
    ui::Point const point{r.x + r.width * .5F, r.y + r.height * .5F};
    float           steps = 0;
    bool            dragged = false;
    workspace.set_viewport_input([&](ui::InputEvent const& event, ui::Rect) {
        using enum ui::InputType;
        if (event.type == Wheel)
            steps += event.wheel + event.wheel_horizontal;
        if (event.type == PointerDown && event.button == ui::PointerButton::Middle)
            return ui::InputReply::Capture;
        if (event.type == PointerMove && event.position.x == 1)
            dragged = true;
        if (event.type == PointerUp)
            return ui::InputReply::Release;
        return ui::InputReply::Handled;
    });
    workspace.input({.type = ui::InputType::Wheel, .position = point, .wheel = 1});
    workspace.input({.type = ui::InputType::Wheel, .position = point, .wheel_horizontal = .5F});
    EXPECT_FLOAT_EQ(steps, 1.5F);
    workspace.input({.type = ui::InputType::PointerDown, .position = point, .button = ui::PointerButton::Middle});
    ASSERT_TRUE(workspace.input_captured());
    workspace.input({.type = ui::InputType::PointerMove, .position = {1, 1}});
    EXPECT_TRUE(dragged);
    workspace.input({.type = ui::InputType::PointerUp, .position = {1, 1}, .button = ui::PointerButton::Middle});
    EXPECT_FALSE(workspace.input_captured());
}

TEST(EditorInputDesktop, CullingSnapshotBounds) {
    using namespace tajs;
    renderer::CullingDecisions decisions;
    decisions.rows.resize(32U * 17U);
    for (auto& row : decisions.rows)
        row.submitted = true;
    auto const grid = decisions.grid(32);
    auto const panel = editor::culling_overlay(grid, 1280, 720);
    EXPECT_EQ(panel.shown, 512U);
    EXPECT_EQ(panel.total, 544U);
    EXPECT_TRUE(panel.truncated());
    EXPECT_EQ(panel.triangles.size(), 36U);
    auto const tiny_panel = editor::culling_overlay(grid, 32, 32);
    EXPECT_EQ(tiny_panel.shown, 0U);
    EXPECT_EQ(tiny_panel.total, 544U);
    EXPECT_TRUE(tiny_panel.triangles.empty());
}

TEST(EditorInputDesktop, GeometryKeysKeepPressModifiers) {
    using namespace tajs;
    TestWindow window;
    window.focus_scene();
    ThreadKeyboard original;
    ASSERT_TRUE(original.valid);
    BYTE       keys[256]{};
    auto const press = [&](unsigned key, LPARAM repeat = 0) {
        ASSERT_TRUE(SetKeyboardState(keys));
        SendMessageW(window.handle(), WM_KEYDOWN, key, repeat);
    };
    for (unsigned i = 0; i < renderer::geometry_shortcuts.size(); ++i) {
        auto const key = '1' + i;
        keys[VK_SHIFT] = 0x80;
        press(key);
        keys[VK_SHIFT] = 0;
        ASSERT_TRUE(SetKeyboardState(keys));
        EXPECT_FALSE(window.take_key(key));
        EXPECT_TRUE(window.take_key(key, true));
        EXPECT_FALSE(window.take_key(key, true));
        press(key);
        EXPECT_TRUE(window.take_key(key));
        keys[VK_SHIFT] = 0x80;
        press(key, 1LL << 30);
        EXPECT_FALSE(window.take_key(key, true));
        keys[VK_CONTROL] = 0x80;
        press(key);
        EXPECT_FALSE(window.take_key(key, true));
        keys[VK_CONTROL] = 0;
        press(key);
        window.suspend_scene_input();
        EXPECT_FALSE(window.take_key(key, true));
    }
}

TEST(EditorInputDesktop, StopRequiresFreshCameraMovementKeys) {
    TestWindow     window;
    ThreadKeyboard original;
    ASSERT_TRUE(original.valid);
    // Exercise the window's native key messages without taking desktop focus.
    BYTE keys[256]{};
    keys['W'] = keys[VK_SHIFT] = 0x80;
    ASSERT_TRUE(SetKeyboardState(keys));
    SendMessageW(window.handle(), WM_KEYDOWN, VK_SHIFT, 0);
    SendMessageW(window.handle(), WM_KEYDOWN, 'W', 0);
    window.suspend_scene_input();
    EXPECT_TRUE(window.scene_key_down('W'));
    EXPECT_TRUE(window.scene_key_down(VK_SHIFT));

    // Stop while moving. Autorepeat must not steer the restored Edit camera.
    window.reset_scene_input();
    SendMessageW(window.handle(), WM_KEYDOWN, 'W', 1LL << 30);
    EXPECT_FALSE(window.scene_key_down('W'));
    EXPECT_FALSE(window.scene_key_down(VK_SHIFT));
    keys['D'] = 0x80;
    ASSERT_TRUE(SetKeyboardState(keys));
    SendMessageW(window.handle(), WM_KEYDOWN, 'D', 0);
    EXPECT_TRUE(window.scene_key_down('D'));
    EXPECT_FALSE(window.scene_key_down('W'));

    keys['W'] = 0;
    ASSERT_TRUE(SetKeyboardState(keys));
    SendMessageW(window.handle(), WM_KEYUP, 'W', 1LL << 30);
    keys['W'] = 0x80;
    ASSERT_TRUE(SetKeyboardState(keys));
    SendMessageW(window.handle(), WM_KEYDOWN, 'W', 0);
    EXPECT_TRUE(window.scene_key_down('W'));
    EXPECT_FALSE(window.scene_key_down(VK_SHIFT));
    EXPECT_FALSE(window.down('W')); // A hidden window still has no native focus.
}

TEST(EditorInputDesktop, QueuedStopCannotRestartOrUndoAfterReturningToEdit) {
    using namespace tajs;
    TestWindow                            window;
    std::vector<editor::WorkspaceCommand> commands;
    editor::Workspace                     workspace(window);
    workspace.set_command_sink([&](editor::WorkspaceCommand command) { commands.push_back(std::move(command)); });
    workspace.set_document_tabs({{.view = 1,
                                  .document = {scene::DocumentKind::Scene, assets::new_asset_id()},
                                  .title = L"Draft",
                                  .scene_state = std::make_shared<editor::SceneDocumentViewState>()}},
                                1);
    scene::SceneDocument  draft;
    assets::AssetDatabase database;
    auto                  simulation = std::make_shared<editor::SceneSimulation>(draft, database, scene::RenderExtraction{}, 0);
    workspace.set_live_world({}, simulation);
    using enum editor::Action;
    // Both clicks precede dispatch. The first can stop the session, but
    // neither the repeated Stop nor the following Undo belongs to Edit.
    for (auto action : {ToggleSimulation, ToggleSimulation, Undo, Redo, UndoProject, RedoProject}) {
        workspace.command({.action = action});
    }
    workspace.set_live_world({}, {});
    EXPECT_EQ(commands.size(), 2U);
    for (auto const& command : commands) {
        auto const& event = std::get<editor::Event>(command);
        EXPECT_EQ(event.action, ToggleSimulation);
        EXPECT_TRUE(event.stop_live_world);
    }
    commands.clear();
    workspace.command({.action = ToggleSimulation});
    workspace.command({.action = Undo});
    ASSERT_EQ(commands.size(), 2U);
    EXPECT_FALSE(std::get<editor::Event>(commands.front()).stop_live_world);
    EXPECT_EQ(std::get<editor::Event>(commands.back()).action, Undo);
}

TEST(EditorInputDesktop, NormalComparisonRejectsStaleProducts) {
    using namespace tajs;
    using namespace assets;
    using enum scene::AssetOperation;
    AssetDatabase original;
    auto          image =
        std::make_shared<ImageAsset const>(ImageAsset{platform::encode_texture_png({16, 16, std::vector<std::uint8_t>(1024, 192)})});
    auto const             id = original.create("Normal", Texture2DAsset{.image = image, .group = TextureGroup::Normal});
    auto const&            record = *original.find(id);
    scene::AssetEdit const choose{.operation = SetTextureCompression, .asset = id, .value = "normal_error"};
    std::unique_ptr<editor::NormalComparisonJob> job;
    auto                                         submit = [&] {
        job.reset();
        ASSERT_TRUE(editor::NormalComparisonJob::begin(job, 7, 3, record, choose));
        EXPECT_THROW(editor::NormalComparisonJob::begin(job, 7, 3, record, choose), std::invalid_argument);
    };
    auto wait = [&](AssetDatabase const& current) {
        auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!job->ready(7, &current)) {
            ASSERT_LT(std::chrono::steady_clock::now(), deadline);
            std::this_thread::yield();
        }
    };
    auto newer = original;
    ASSERT_TRUE(scene::apply_asset_edit(newer, {.operation = SetTextureCompression, .asset = id, .value = "none"}).changed);
    ASSERT_NO_FATAL_FAILURE(submit());
    ASSERT_NO_FATAL_FAILURE(wait(original));
    EXPECT_FALSE(job->take(7, &newer));
    EXPECT_TRUE(newer.find(id)->get<Texture2DAsset>()->compression_override);
    ASSERT_NO_FATAL_FAILURE(submit());
    job->observe(7, &newer);
    ASSERT_NO_FATAL_FAILURE(wait(original));
    EXPECT_FALSE(job->take(7, &original)); // Undo cannot revive a discarded result.
    ASSERT_NO_FATAL_FAILURE(submit());
    ASSERT_NO_FATAL_FAILURE(wait(original));
    EXPECT_FALSE(job->take(8, &original)); // Same IDs after reopening.
    ASSERT_NO_FATAL_FAILURE(submit());
    ASSERT_NO_FATAL_FAILURE(wait(original));
    EXPECT_FALSE(job->take(7, nullptr)); // Closed view.
    ASSERT_NO_FATAL_FAILURE(submit());
    auto       unrelated = original;
    auto const other = unrelated.create("Other", MaterialAsset{});
    ASSERT_NO_FATAL_FAILURE(wait(original));
    auto result = job->take(7, &unrelated);
    ASSERT_TRUE(result && result->normal_selection);
    EXPECT_EQ(result->compression, TextureCompression::BC7);
    unrelated.replace(id, std::move(*result));
    EXPECT_NE(unrelated.find(other), nullptr);
    EXPECT_FALSE(record.get<Texture2DAsset>()->normal_selection);
    job.reset();
    EXPECT_FALSE(editor::NormalComparisonJob::begin(
        job, 7, 3, *unrelated.find(id),
        {.operation = SetTextureCompression, .asset = id, .property = "texture.normal_limit", .value = "1"}));
    ASSERT_TRUE(editor::NormalComparisonJob::begin(job, 7, 3, *unrelated.find(id),
                                                   {.operation = SetTextureMipmaps, .asset = id, .value = "false"}));
    ASSERT_NO_FATAL_FAILURE(wait(unrelated));
    auto single = job->take(7, &unrelated);
    ASSERT_TRUE(single && single->normal_selection);
    EXPECT_EQ(single->normal_selection->xyz_bytes, 1024U);
    EXPECT_FALSE(single->generate_mips);
}

TEST(EditorInputDesktop, NormalCompressionInspector) {
    using namespace tajs;
    using namespace assets;
    TestWindow        window;
    editor::Workspace workspace(window);
    auto              database = std::make_shared<AssetDatabase>();
    core::RgbaImage   input{16, 16, {}};
    for (unsigned i = 0; i < 256; ++i) {
        input.pixels.insert(input.pixels.end(), {204, 128, 25, 255});
    }
    auto const image = std::make_shared<ImageAsset const>(ImageAsset{platform::encode_texture_png(input)});
    auto const id = database->create("Normal", Texture2DAsset{.image = image, .group = TextureGroup::Normal});
    workspace.resize(1600.F, 1080.F);
    workspace.set_native_assets(database, id);
    workspace.set_document_tabs({{.view = 1,
                                  .document = {scene::DocumentKind::Asset, id},
                                  .title = L"Normal",
                                  .dirty = false,
                                  .asset_state = std::make_shared<editor::AssetDocumentViewState>()}},
                                1);
    std::vector<editor::AssetEvent> events;
    workspace.set_command_sink([&](editor::WorkspaceCommand command) {
        if (auto event = std::get_if<editor::AssetEvent>(&command)) {
            events.push_back(*event);
        }
    });
    auto commit = [&] {
        ASSERT_EQ(events.size(), 1U);
        auto const& event = events.front();
        ASSERT_EQ(event.action, editor::AssetAction::SetTextureCompression);
        ASSERT_EQ(event.asset, id);
        ASSERT_TRUE(event.value);
        auto next = std::make_shared<AssetDatabase>(*database);
        ASSERT_TRUE(scene::apply_asset_edit(*next, {.operation = scene::AssetOperation::SetTextureCompression,
                                                    .asset = id,
                                                    .property = event.property,
                                                    .value = std::string(event.value->begin(), event.value->end())})
                        .changed);
        database = std::move(next);
        events.clear();
        workspace.set_native_assets(database, id);
    };
    auto choose = [&](std::string_view item) {
        ASSERT_TRUE(workspace.semantic_tree().perform("asset_inspector.compression", ui::Action::Activate));
        ASSERT_TRUE(workspace.semantic_tree().perform(std::string("asset.compression.") + std::string(item), ui::Action::Activate));
        ASSERT_NO_FATAL_FAILURE(commit());
    };
    ASSERT_NO_FATAL_FAILURE(choose("normal_error"));
    auto check = [&](std::string const& key, std::wstring_view value) {
        auto const* entry = workspace.semantic_tree().find("asset_inspector." + key);
        ASSERT_NE(entry, nullptr);
        EXPECT_TRUE(entry->label.contains(value)) << key;
        EXPECT_GT(entry->visible_bounds.width, 0);
    };
    check("compression", L"Auto · normal error");
    check("bc5_error", L"Negative source Z");
    check("bc7_error", L"Pass");
    check("normal_product", L"BC7");
    check("normal_saving", L"996 B");
    ASSERT_TRUE(workspace.semantic_tree().perform("asset_inspector.normal_limit", ui::Action::SetValue, L"0.1"));
    ASSERT_NO_FATAL_FAILURE(commit());
    check("bc7_error", L"Over limit");
    check("normal_product", L"Uncompressed");
    ASSERT_NO_FATAL_FAILURE(choose("automatic"));
    EXPECT_EQ(workspace.semantic_tree().find("asset_inspector.normal_limit"), nullptr);
    check("compression", L"Auto (Uncompressed)");
}

TEST(EditorInputDesktop, GeometryViewShortcuts) {
    using namespace tajs;
    TestWindow                            window;
    std::vector<editor::WorkspaceCommand> commands;
    editor::Workspace                     workspace(window);
    workspace.set_command_sink([&](editor::WorkspaceCommand command) { commands.push_back(std::move(command)); });
    workspace.resize(1600.F, 1080.F);
    workspace.set_document_tabs({{.view = 1,
                                  .document = {scene::DocumentKind::Scene, assets::new_asset_id()},
                                  .title = L"Geometry",
                                  .scene_state = std::make_shared<editor::SceneDocumentViewState>()}},
                                1);
    auto const lighting = std::format("output.{}", static_cast<int>(renderer::Output::Lighting));
    workspace.show_view_picker();
    auto const& tree = workspace.semantic_tree();
    ASSERT_NE(tree.find(lighting + ".section"), nullptr);
    EXPECT_EQ(tree.find(lighting + ".section")->label, L"Scene");
    ASSERT_TRUE(workspace.semantic_tree().perform(lighting + ".star", ui::Action::Activate));
    EXPECT_EQ(workspace.layout_preferences().starred_outputs, "|lighting|");
    ASSERT_EQ(commands.size(), 1U);
    EXPECT_EQ(std::get<editor::Event>(commands.front()).action, editor::Action::SaveWorkspaceLayout);
    workspace.show_view_picker();
    ASSERT_NE(workspace.semantic_tree().find(lighting + ".section"), nullptr);
    EXPECT_EQ(workspace.semantic_tree().find(lighting + ".section")->label, L"Starred");
    ASSERT_TRUE(workspace.semantic_tree().perform(lighting + ".star", ui::Action::Activate));
    EXPECT_TRUE(workspace.layout_preferences().starred_outputs.empty());
    for (auto output : {renderer::Output::Lighting, renderer::Output::DirectSpecular}) {
        renderer::FrameOptions frame;
        frame.output = output;
        frame.normal_comparison = {renderer::NormalFilter::Shaded, renderer::HemisphereCorrection::LimitXY};
        // Each section changes one dimension and retains the others.
        auto const choose = [&](std::string const& entry, renderer::NormalComparison expected) {
            workspace.set_view(L"Scene", L"Project", false, editor::TransformTool::Select, frame, {}, true);
            commands.clear();
            workspace.show_view_picker();
            if (output == renderer::Output::DirectSpecular) {
                ASSERT_TRUE(workspace.semantic_tree().perform("menu.search", ui::Action::SetValue, L"Direct specular"));
            }
            auto const id = std::format("output.{}", static_cast<int>(output));
            ASSERT_TRUE(workspace.semantic_tree().perform(id, ui::Action::Activate));
            if (entry.starts_with(".relief.")) {
                ASSERT_TRUE(workspace.semantic_tree().perform("menu.search", ui::Action::SetValue, L"Height map"));
            }
            ASSERT_TRUE(workspace.semantic_tree().perform(id + entry, ui::Action::Activate)) << entry;
            ASSERT_EQ(commands.size(), 1U);
            auto const& event = std::get<editor::Event>(commands.front());
            EXPECT_EQ(event.action, editor::Action::SetOutput);
            EXPECT_EQ(event.index, static_cast<int>(output));
            EXPECT_EQ(event.normal_comparison, expected);
        };
        frame.technique = renderer::Technique::RayTraced;
        for (auto relief : {renderer::ReliefMode::Current, renderer::ReliefMode::Limited, renderer::ReliefMode::Metric,
                            renderer::ReliefMode::Shadowed, renderer::ReliefMode::Connected}) {
            choose(std::string(".relief.") + renderer::relief_names[static_cast<unsigned>(relief)],
                   {renderer::NormalFilter::Shaded, renderer::HemisphereCorrection::LimitXY, relief});
        }
        frame.normal_comparison.relief = renderer::ReliefMode::Shadowed;
        for (auto mode : {renderer::NormalFilter::Current, renderer::NormalFilter::Mean, renderer::NormalFilter::Variance,
                          renderer::NormalFilter::Shaded}) {
            choose(std::string(".normal.") + renderer::normal_filter_names[static_cast<unsigned>(mode)],
                   {mode, renderer::HemisphereCorrection::LimitXY, renderer::ReliefMode::Shadowed});
        }
        for (auto correction :
             {renderer::HemisphereCorrection::Current, renderer::HemisphereCorrection::LimitXY, renderer::HemisphereCorrection::Tilt,
              renderer::HemisphereCorrection::Both, renderer::HemisphereCorrection::ViewIndependent}) {
            auto const entry = std::string(".hemisphere.") + renderer::hemisphere_names[static_cast<unsigned>(correction)];
            frame.primary_visibility = scene::PrimaryVisibility::Raster;
            choose(entry, {renderer::NormalFilter::Shaded, correction, renderer::ReliefMode::Shadowed});
            frame.primary_visibility = scene::PrimaryVisibility::SoftwareRay;
            choose(entry, {renderer::NormalFilter::Current, correction});
        }
        workspace.set_view(L"Scene", L"Project", false, editor::TransformTool::Select, {}, {}, true);
    }
    for (bool shift : {false, true}) {
        for (unsigned i = 0; i < (shift ? renderer::geometry_shortcuts.size() : 9U); ++i) {
            commands.clear();
            workspace.show_view_picker();
            workspace.input({.type = ui::InputType::KeyDown, .key = '1' + i, .shift = shift});
            ASSERT_EQ(commands.size(), 1U);
            auto const* event = std::get_if<editor::Event>(&commands.front());
            ASSERT_NE(event, nullptr);
            EXPECT_EQ(event->action, editor::Action::SetOutput);
            EXPECT_EQ(event->index, static_cast<int>(shift ? renderer::geometry_shortcuts[i] : renderer::viewport_outputs[i]));
        }
    }
}

TEST(EditorInputDesktop, GeometryFixturesLaunchWithoutScene) {
    using namespace tajs;
    TestWindow                            window;
    std::vector<editor::WorkspaceCommand> commands;
    editor::Workspace                     workspace(window);
    workspace.set_command_sink([&](editor::WorkspaceCommand command) { commands.push_back(std::move(command)); });
    workspace.resize(1600.F, 1080.F);
    ASSERT_NE(workspace.semantic_tree().find("status.save"), nullptr);
    workspace.show_open_menu();
    // At default density the history command must not push Open another
    // viewport out of the initial menu and off the automation tree.
    for (auto action : {editor::Action::ProjectHistory, editor::Action::NewSceneViewport}) {
        auto const* row = workspace.semantic_tree().find(std::format("command.{}.menu", static_cast<unsigned>(action)));
        ASSERT_TRUE(row);
        EXPECT_LE(row->bounds.bottom(), workspace.semantic_tree().find("menu.items")->bounds.bottom());
    }
    ASSERT_TRUE(workspace.semantic_tree().perform("menu.items", ui::Action::SetScrollPercent, L"-1 100"));
    auto const item = std::format("command.{}.menu", static_cast<unsigned>(editor::Action::GeometryLab));
    ASSERT_TRUE(workspace.semantic_tree().perform(item, ui::Action::Activate));
    ASSERT_EQ(commands.size(), 1U);
    auto const* event = std::get_if<editor::Event>(&commands.front());
    ASSERT_NE(event, nullptr);
    EXPECT_EQ(event->action, editor::Action::GeometryLab);
}

TEST(EditorInputDesktop, HistoryReviewKeepsItsScopeWhenTheWorkspaceChanges) {
    using namespace tajs;
    TestWindow                            window;
    std::vector<editor::WorkspaceCommand> commands;
    editor::Workspace                     workspace(window);
    workspace.set_command_sink([&](editor::WorkspaceCommand command) { commands.push_back(std::move(command)); });
    workspace.resize(960.F, 540.F);
    scene::DocumentKey const    source{scene::DocumentKind::Scene, assets::new_asset_id()};
    editor::HistoryScope const  scope{3, source};
    scene::HistoryPreview const combined{.action = 7, .documents = {"Campus", "Lamp Glass"}, .label = "Create and assign material"};
    workspace.set_view(L"Campus", L"Project", true, editor::TransformTool::Select, {}, {}, true);
    workspace.set_history(scope, combined, {});
    auto const* undo = workspace.semantic_tree().find("command.109");
    ASSERT_TRUE(undo);
    EXPECT_NE(undo->semantics.help.find(L"Create and assign material"), std::wstring::npos);
    EXPECT_NE(undo->semantics.help.find(L"Campus\nLamp Glass"), std::wstring::npos);
    // Reopening the menu on a different action must invalidate a queued
    // automation request for the previous row, even with an identical label.
    auto const menu_binding = [&](std::uint64_t id) {
        workspace.show_open_menu([&](editor::Action action) {
            auto proposal = combined;
            proposal.action = action == editor::Action::UndoProject ? id : 0U;
            return proposal;
        });
        auto const* item = workspace.semantic_tree().find("command.669.menu");
        EXPECT_TRUE(item);
        auto const binding = item ? item->target_id : std::string{};
        workspace.input({.type = ui::InputType::KeyDown, .key = VK_ESCAPE});
        return binding;
    };
    auto const previous = menu_binding(7);
    EXPECT_NE(previous, menu_binding(8));
    auto many = combined;
    many.detail = "Content/Props → Content/Lighting";
    many.document_count = 10000;
    workspace.set_history(scope, many, {});
    undo = workspace.semantic_tree().find("command.109");
    ASSERT_TRUE(undo);
    EXPECT_NE(undo->semantics.help.find(L"Content/Props → Content/Lighting"), std::wstring::npos);
    EXPECT_NE(undo->semantics.help.find(L"See all 10000 documents in Project history."), std::wstring::npos);
    workspace.resize(484.F, 360.F);
    workspace.semantic_tree().focus("status.save");
    auto const open = [&](bool blocked) {
        workspace.show_history([&](editor::Action action) -> std::vector<scene::HistoryPreview> {
            if (action == editor::Action::Undo || action == editor::Action::UndoProject) {
                auto proposal = combined;
                if (blocked) {
                    proposal.conflict = "Another Scene still uses Lamp Glass.";
                }
                return {proposal};
            }
            return {};
        });
    };
    open(true);
    auto const* detail = workspace.semantic_tree().find("history.review.detail");
    ASSERT_TRUE(detail);
    EXPECT_EQ(detail->label, L"Another Scene still uses Lamp Glass.\nCampus\nLamp Glass");
    EXPECT_FALSE(workspace.semantic_tree().perform("history.apply", ui::Action::Activate));
    workspace.input({.type = ui::InputType::KeyDown, .key = 'Z', .control = true});
    workspace.input({.type = ui::InputType::KeyDown, .key = VK_ESCAPE});
    ASSERT_TRUE(workspace.semantic_tree().focused());
    EXPECT_EQ(workspace.semantic_tree().focused()->id, "status.save");
    EXPECT_TRUE(commands.empty());

    open(false);
    ASSERT_TRUE(workspace.semantic_tree().perform("history.document", ui::Action::Select));
    ASSERT_TRUE(workspace.semantic_tree().find("history.review.detail"));
    EXPECT_EQ(workspace.semantic_tree().find("history.review.detail")->label, L"Campus\nLamp Glass");
    // Refresh resets the transaction counter. Reusing the same number in
    // a new scope cannot retarget the proposal already on screen.
    workspace.set_history({4, scene::DocumentKey{scene::DocumentKind::Asset, assets::new_asset_id()}}, combined, {});
    ASSERT_TRUE(workspace.semantic_tree().perform("history.apply", ui::Action::Activate));
    ASSERT_EQ(commands.size(), 1U);
    auto const* event = std::get_if<editor::Event>(&commands.front());
    ASSERT_TRUE(event);
    EXPECT_EQ(event->action, editor::Action::Undo);
    EXPECT_EQ(event->history_action, 7U);
    EXPECT_EQ(event->history_scope, scope);
}

TEST(EditorInputDesktop, AppearancePreviewRevertSaveFailureAndMultiHostSync) {
    using namespace tajs;
    TestWindow                main_win, secondary_win;
    editor::Workspace         main_host(main_win), secondary_host(secondary_win);
    editor::EditorPreferences applied{};
    bool                      fail_save = true;
    auto const                sync_hosts = [&] {
        main_host.set_view(L"Scene", L"Proj", false, editor::TransformTool::Select, {}, applied, true);
        secondary_host.set_view(L"Scene", L"Proj", false, editor::TransformTool::Select, {}, applied, true);
    };
    std::shared_ptr<editor::Workspace::PreferencesView> view;
    view = editor::Workspace::create_preferences_view(applied, [&] {
        editor::Workspace::apply_preferences_draft(*view, [&](editor::EditorPreferences const& draft) {
            if (fail_save) {
                throw std::runtime_error("Simulated save failure");
            }
            applied = draft;
            sync_hosts();
        });
    });
    main_host.bind_preferences(view);
    main_host.set_document_tabs(
        {{.view = 1, .document = {scene::DocumentKind::ProjectSettings, assets::new_asset_id()}, .title = L"Settings", .dirty = false}}, 1);
    secondary_host.set_document_tabs({{.view = 2,
                                       .document = {scene::DocumentKind::Scene, assets::new_asset_id()},
                                       .title = L"Detached",
                                       .dirty = false,
                                       .scene_state = std::make_shared<editor::SceneDocumentViewState>()}},
                                     2);
    sync_hosts();
    main_host.resize(1280.F, 840.F);
    secondary_host.resize(900.F, 640.F);

    auto const initial_main_em = main_host.semantic_tree().find("status.message")->text_style->effective_em_dip;
    auto const initial_sec_em = secondary_host.semantic_tree().find("status.message")->text_style->effective_em_dip;
    EXPECT_FLOAT_EQ(initial_main_em, 13.F);
    EXPECT_FLOAT_EQ(initial_sec_em, 13.F);

    // Edit text scale in Settings draft: preview updates inside Settings, while both live hosts stay unchanged before Apply.
    ASSERT_TRUE(main_host.semantic_tree().perform("prefs.appearance.text_scale.value", ui::Action::SetValue, L"125"));
    EXPECT_TRUE(editor::Workspace::preferences_dirty(*view));
    auto const* preview_btn = main_host.semantic_tree().find("prefs.appearance.preview.button");
    ASSERT_NE(preview_btn, nullptr);
    ASSERT_NE(preview_btn->text_style, nullptr);
    EXPECT_NEAR(preview_btn->text_style->effective_em_dip, 13.F * 1.25F, 0.05F);
    EXPECT_FLOAT_EQ(main_host.semantic_tree().find("status.message")->text_style->effective_em_dip, 13.F);
    EXPECT_FLOAT_EQ(secondary_host.semantic_tree().find("status.message")->text_style->effective_em_dip, 13.F);

    // Failed persistence retains draft and leaves applied host profile untouched.
    ASSERT_TRUE(main_host.semantic_tree().perform("settings.apply", ui::Action::Activate));
    EXPECT_TRUE(editor::Workspace::preferences_dirty(*view));
    EXPECT_FLOAT_EQ(applied.ui_text_scale, 100.F);
    EXPECT_FLOAT_EQ(main_host.semantic_tree().find("status.message")->text_style->effective_em_dip, 13.F);

    // Revert restores the saved draft and preview.
    ASSERT_TRUE(main_host.semantic_tree().perform("settings.revert", ui::Action::Activate));
    EXPECT_FALSE(editor::Workspace::preferences_dirty(*view));
    EXPECT_NEAR(main_host.semantic_tree().find("prefs.appearance.preview.button")->text_style->effective_em_dip, 13.F, 0.05F);

    // Applying when save succeeds broadcasts the updated typography profile to both main and secondary hosts.
    fail_save = false;
    ASSERT_TRUE(main_host.semantic_tree().perform("prefs.appearance.text_scale.value", ui::Action::SetValue, L"120"));
    ASSERT_TRUE(main_host.semantic_tree().perform("settings.apply", ui::Action::Activate));
    EXPECT_FALSE(editor::Workspace::preferences_dirty(*view));
    EXPECT_FLOAT_EQ(applied.ui_text_scale, 120.F);
    EXPECT_NEAR(main_host.semantic_tree().find("status.message")->text_style->effective_em_dip, 13.F * 1.2F, 0.05F);
    EXPECT_NEAR(secondary_host.semantic_tree().find("status.message")->text_style->effective_em_dip, 13.F * 1.2F, 0.05F);
}
