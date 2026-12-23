#include "editor/diagnostics/viewport_timeline.h"
#include "editor/diagnostics/diagnostics.h"

#include <algorithm>
#include <string_view>

namespace tajs::editor {
namespace {
double offset(std::uint64_t time, std::uint64_t origin, std::uint64_t frequency) {
    double const delta = time >= origin ? static_cast<double>(time - origin) : -static_cast<double>(origin - time);
    return delta * 1000. / static_cast<double>(frequency);
}
}

TimelineSpan ViewportTimeline::window(unsigned zoom, unsigned page) const {
    double const start =
        std::min({0., previous_scene.value_or(scene).begin, previous_list.value_or(scene).begin, list.value_or(scene).begin});
    double const end = std::max({record.end, submit.end, scene.end, list.value_or(scene).end, present.value_or(scene).end});
    zoom = std::max(1U, zoom);
    page = std::min(page, zoom - 1U);
    double const width = (end - start) / zoom;
    return {start + page * width, start + (page + 1U) * width};
}

std::optional<ViewportTimeline> viewport_timeline(DiagnosticsView const& state) {
    auto const frame = state.selected_frame();
    if (!frame || !frame->submission_gpu_ms() || !frame->context.view_id)
        return {};
    auto const& batch = frame->submission;
    auto const& cal = frame->gpu.calibration;
    // Windows GetClockCalibration pairs GPU ticks with QPC, domain 2.
    if (!cal.valid || !batch.complete() || !batch.queue_id || cal.queue_id != batch.queue_id || !frame->submission_id ||
        batch.submission_id != frame->submission_id || frame->cpu_clock_domain != 2 || !cal.cpu_frequency ||
        cal.cpu_frequency != frame->cpu_frequency || cal.gpu_frequency != frame->gpu.frequency || !frame->record_begin_ticks ||
        frame->record_end_ticks < frame->record_begin_ticks || !cal.collection_end_ns || batch.execute_ns < cal.collection_end_ns ||
        cal.collection_end_ns < frame->record_end_ns)
        return {};
    auto const       cpu = [&](std::uint64_t time) { return offset(time, frame->record_begin_ticks, cal.cpu_frequency); };
    auto const       ns = [&](std::uint64_t time) { return offset(time, frame->record_begin_ns, 1'000'000'000); };
    auto const       gpu = [&](std::uint64_t time) { return cpu(cal.cpu_ticks) + offset(time, cal.gpu_ticks, cal.gpu_frequency); };
    ViewportTimeline result;
    result.record = {0., cpu(frame->record_end_ticks)};
    // The CPU submission bracket includes instrumentation after calibration.
    result.submit = {ns(cal.collection_end_ns), ns(batch.execute_ns)};
    result.scene = {gpu(frame->gpu.ticks.front()), gpu(frame->gpu.ticks.back())};
    if (result.scene.end <= result.scene.begin)
        return {};
    renderer::CompletedRenderFrame const* previous = nullptr;
    for (auto const& item : state.history()) {
        auto const& context = item->context;
        if (item->renderer_id == frame->renderer_id && item->frame_id < frame->frame_id &&
            (!previous || previous->frame_id < item->frame_id) && context.view_id == frame->context.view_id &&
            context.host_id == frame->context.host_id && context.project_generation == frame->context.project_generation &&
            context.cadence_epoch == frame->context.cadence_epoch && item->submission.queue_id == batch.queue_id &&
            item->gpu.frequency == cal.gpu_frequency && item->submission_gpu_ms() && item->gpu.ticks.back() <= frame->gpu.ticks.front()) {
            previous = item.get();
            result.previous_scene = {gpu(item->gpu.ticks.front()), gpu(item->gpu.ticks.back())};
        }
    }
    auto const* snapshot = state.snapshot();
    if (!snapshot)
        return result;
    for (auto it = snapshot->events.rbegin(); it != snapshot->events.rend(); ++it) {
        auto const& e = *it;
        if (e.kind != diagnostics::EventKind::GpuPass || e.status != diagnostics::Status::Valid || e.payload[3] != batch.queue_id ||
            e.payload[2] != cal.gpu_frequency || std::string_view(e.label.data()) != "GPU.Submission.Envelope")
            continue;
        auto const contains = [&](renderer::CompletedRenderFrame const& f) {
            return e.related_id == f.submission_id && e.payload[0] <= f.gpu.ticks.front() && e.payload[1] >= f.gpu.ticks.back();
        };
        if (contains(*frame))
            result.list = {gpu(e.payload[0]), gpu(e.payload[1])};
        else if (previous && contains(*previous))
            result.previous_list = {gpu(e.payload[0]), gpu(e.payload[1])};
        if (result.list && (!previous || result.previous_list))
            break;
    }
    if (snapshot->clock.domain == frame->cpu_clock_domain && snapshot->clock.frequency == cal.cpu_frequency) {
        for (auto const& sample : snapshot->frames) {
            if (sample.kind == diagnostics::FrameKind::Present && sample.status == diagnostics::Status::Valid &&
                sample.submission_id == frame->submission_id && sample.host_id == frame->context.host_id && sample.end > sample.begin) {
                result.present = {cpu(sample.begin), cpu(sample.end)};
                break;
            }
        }
    }
    return result;
}
} // namespace tajs::editor
