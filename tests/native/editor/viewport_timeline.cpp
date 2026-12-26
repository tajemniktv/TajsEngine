#include "tests/support/environment.h"
#include "editor/diagnostics/diagnostics.h"
#include "editor/diagnostics/viewport_timeline.h"
#include "editor/workspace.h"
#include "engine/platform/window.h"

#include <memory>

TEST(EditorInputDesktop, ViewportTimelineCalibratesQueueAndRejectsMismatchedSamples) {
    using namespace tajs;
    auto view = std::make_shared<editor::DiagnosticsView>();
    auto frame = std::make_shared<renderer::CompletedRenderFrame>();
    frame->context.view_id = 1;
    frame->frame_id = 105;
    frame->status = frame->gpu.status = diagnostics::Status::Valid;
    frame->cpu_frequency = 10000;
    frame->cpu_clock_domain = 2;
    frame->record_begin_ticks = 1000;
    frame->record_end_ticks = 1020;
    frame->record_begin_ns = 100'000'000;
    frame->record_end_ns = 102'000'000;
    frame->submission.phase = graphics::SubmissionPhase::Completed;
    frame->submission.queue_id = 4;
    frame->submission_id = frame->submission.submission_id = 80;
    frame->submission.execute_ns = 103'000'000;
    frame->gpu.frequency = 1000;
    frame->gpu.calibration = {.queue_id = 4,
                              .gpu_ticks = 200,
                              .cpu_ticks = 1020,
                              .gpu_frequency = 1000,
                              .cpu_frequency = 10000,
                              .collection_begin_ns = 102'000'000,
                              .collection_end_ns = 102'100'000,
                              .valid = true};
    frame->gpu.ticks.resize(renderer::stages.size() + 1U, 202);
    frame->gpu.ticks.back() = 206;
    auto earlier = std::make_shared<renderer::CompletedRenderFrame>(*frame);
    earlier->frame_id = 90;
    earlier->submission_id = earlier->submission.submission_id = 72;
    earlier->gpu.ticks.assign(renderer::stages.size() + 1U, 196);
    earlier->gpu.ticks.back() = 200;
    view->render_frames = {earlier, frame};
    auto snapshot = std::make_shared<diagnostics::Snapshot>();
    auto event = diagnostics::make_event(diagnostics::EventKind::GpuPass, diagnostics::Category::Render, "GPU.Submission.Envelope");
    event.related_id = 80;
    event.payload = {201, 208, 1000, 4};
    snapshot->events.push_back(event);
    view->live = snapshot;
    auto result = editor::viewport_timeline(*view);
    ASSERT_TRUE(result && result->previous_scene && result->list);
    EXPECT_DOUBLE_EQ(result->scene.begin, 4.);
    EXPECT_DOUBLE_EQ(result->previous_scene->begin, -2.);
    EXPECT_DOUBLE_EQ(result->submit.duration(), .9);
    EXPECT_DOUBLE_EQ(result->window(2, 1).begin, 4.);
    EXPECT_DOUBLE_EQ(result->window(2, 1).end, 10.);
    view->page = editor::DiagnosticsPage::Timeline;
    platform::Window window(nullptr);
    window.set_quit_on_destroy(false);
    editor::Workspace workspace(window);
    workspace.resize(1280.F, 900.F);
    workspace.bind_diagnostics(view);
    if (!workspace.diagnostics_visible())
        workspace.toggle_diagnostics();
    ASSERT_TRUE(workspace.semantic_tree().perform("diagnostics.timeline.in", ui::Action::Activate));
    EXPECT_EQ(view->timeline_zoom, 2U);
    ASSERT_TRUE(workspace.semantic_tree().perform("diagnostics.timeline.right", ui::Action::Activate));
    EXPECT_EQ(view->timeline_window, 1U);
    ASSERT_TRUE(workspace.semantic_tree().perform("diagnostics.timeline.fit", ui::Action::Activate));
    EXPECT_EQ(view->timeline_zoom, 1U);
    snapshot->events.front().payload[3] = 5;
    earlier->context.view_id = 2;
    result = editor::viewport_timeline(*view);
    ASSERT_TRUE(result);
    EXPECT_FALSE(result->list);
    EXPECT_FALSE(result->previous_scene);
    frame->gpu.calibration.valid = false;
    EXPECT_FALSE(editor::viewport_timeline(*view));
    frame->gpu.calibration.valid = true;
    frame->cpu_clock_domain = 1;
    EXPECT_FALSE(editor::viewport_timeline(*view));
}
