#include "engine/platform/diagnostics/failure_bundle.h"
#include "engine/core/diagnostics/session.h"
#include "engine/platform/diagnostics/process_metrics.h"

#include <algorithm>
#include <format>
#include <span>
#include <unordered_map>

namespace tajs::platform::diagnostics {
namespace {
using namespace tajs::diagnostics;

using PathPhases = std::unordered_map<Id, Event const*>;

std::string describe_scene(FrameSummary const& frame, PathPhases const& phases) {
    auto result = std::format("frame {} | {}x{} | {}", frame.id, frame.width, frame.height, text_view(frame.label));
    if (auto const it = phases.find(frame.id); it != phases.end()) {
        auto const& phase = *it->second;
        result += std::format(" | phase {}/{} ({:.0f} pixel samples)", phase.payload[0] + 1U, phase.payload[1], phase.value);
    }
    if (frame.sample_end > frame.sample_begin) {
        result += std::format(" | samples [{}, {})", frame.sample_begin, frame.sample_end);
    }
    if (frame.gpu_status == Status::Valid) {
        result += std::format(" | GPU {:.2f} ms", frame.gpu_elapsed_ms);
    }
    return result;
}

std::string recent_scene_error(std::span<FrameSummary const> frames, std::span<Event const> events) {
    // A partial phase does real work without advancing the whole-image
    // sample count. A no-progress redraw has no such event.
    PathPhases phases;
    for (auto const& event : events) {
        if (event.kind == EventKind::Counter && event.frame_id && text_view(event.label) == "Path.PhasePixelSamples" &&
            event.payload[1] > 1 && event.payload[0] < event.payload[1]) {
            phases.emplace(event.frame_id, &event);
        }
    }
    auto const traced = [&](FrameSummary const& frame) { return frame.sample_end > frame.sample_begin || phases.contains(frame.id); };
    FrameSummary const* failed = nullptr;
    for (auto it = frames.rbegin(); it != frames.rend(); ++it) {
        auto const& frame = *it;
        if (frame.kind != FrameKind::Scene || frame.generated || frame.reused_image) {
            continue;
        }
        if (!failed) {
            if (frame.status == Status::Error || frame.gpu_status == Status::Error) {
                failed = &frame;
            }
            continue;
        }

        // Interleaved views, composition and no-progress redraws are not
        // earlier samples of the same workload. Readback can also lag submission.
        bool const valid_gpu =
            frame.gpu_status == Status::Valid || frame.gpu_status == Status::NotRecorded || frame.gpu_status == Status::Unsupported;
        if (frame.view_id != failed->view_id || frame.renderer_id != failed->renderer_id ||
            frame.project_generation != failed->project_generation || frame.begin > failed->begin ||
            text_view(frame.label) != text_view(failed->label) || frame.status != Status::Valid || !valid_gpu ||
            (traced(*failed) && !traced(frame))) {
            continue;
        }
        return std::format("Last scene error: {}\nPrevious valid scene: {}", describe_scene(*failed, phases),
                           describe_scene(frame, phases));
    }
    return failed ? std::format("Last scene error: {}", describe_scene(*failed, phases)) : std::string{};
}
} // namespace

FailureBundle write_failure_bundle(std::filesystem::path const& directory, std::string_view error, bool include_scene_context) noexcept {
    FailureBundle result;
    try {
        auto event = tajs::diagnostics::make_event(tajs::diagnostics::EventKind::Diagnostic, tajs::diagnostics::Category::Device,
                                                   "Application.Failure", error);
        event.status = tajs::diagnostics::Status::Error;
        tajs::diagnostics::record(event);
        auto                           snapshot = tajs::diagnostics::recorder().snapshot();
        tajs::diagnostics::SessionData data;
        data.id = tajs::diagnostics::next_id();
        data.clock_name = snapshot.clock.name;
        data.clock_domain = snapshot.clock.domain;
        data.clock_frequency = snapshot.clock.frequency;
        data.settings = snapshot.settings;
        data.statistics_begin = data.statistics_end = snapshot.statistics;
        data.begin = snapshot.captured_at;
        data.end = snapshot.captured_at;
        data.trigger = data.end;
        data.complete = false;
        data.truncated = snapshot.statistics.events_overwritten != 0 || snapshot.statistics.frames_overwritten != 0 ||
                         snapshot.statistics.contention_drops != 0;
        data.manifest.session_name = "Failure";
        // Reuse the bounded, UTF-8-safe payload for failure metadata too.
        data.manifest.metadata["failure"] = event.detail.data();
        data.manifest.metadata["failure_text_truncated"] = event.text_truncated ? "true" : "false";
        data.manifest.metadata["scope"] = "bounded recent records; no GPU wait; no automatic upload";
        auto const pending_events = snapshot.publication_cut.event_sequence > snapshot.event_cursor
                                        ? snapshot.publication_cut.event_sequence - snapshot.event_cursor
                                        : 0;
        auto const pending_frames = snapshot.publication_cut.frame_sequence > snapshot.frame_cursor
                                        ? snapshot.publication_cut.frame_sequence - snapshot.frame_cursor
                                        : 0;
        data.manifest.metadata["pending_event_reservations"] = std::to_string(pending_events);
        data.manifest.metadata["pending_frame_reservations"] = std::to_string(pending_frames);
        data.truncated |= pending_events != 0 || pending_frames != 0;
        auto process = ProcessMetricsSampler{}.sample();
        if (process.memory_valid) {
            data.manifest.metadata["process_private_commit_bytes"] = std::to_string(process.private_commit_bytes);
            data.manifest.metadata["process_working_set_bytes"] = std::to_string(process.working_set_bytes);
        }
        data.events = std::move(snapshot.events);
        data.frames = std::move(snapshot.frames);
        auto trim = [](auto& records, auto limit) {
            auto const removed = records.size() > limit ? records.size() - limit : 0;
            records.erase(records.begin(), records.begin() + static_cast<std::ptrdiff_t>(removed));
            return removed;
        };
        data.dropped_events = trim(data.events, data.settings.capture_event_limit) + snapshot.statistics.events_overwritten +
                              snapshot.statistics.event_contention_drops + snapshot.statistics.event_queue_overflows;
        data.dropped_frames = trim(data.frames, data.settings.capture_frame_limit) + snapshot.statistics.frames_overwritten +
                              snapshot.statistics.frame_contention_drops + snapshot.statistics.frame_queue_overflows;
        data.truncated |= data.dropped_events != 0 || data.dropped_frames != 0;
        for (auto& value : data.events) {
            data.begin = std::min(data.begin, value.begin);
            value.boundary_truncated |= value.status == tajs::diagnostics::Status::Pending || value.end > data.end;
        }
        for (auto const& value : data.frames)
            data.begin = std::min(data.begin, value.begin);
        if (include_scene_context) {
            result.scene_context = recent_scene_error(data.frames, data.events);
            if (!result.scene_context.empty()) {
                data.manifest.metadata["recent_scene_error"] = result.scene_context;
            }
        }
        tajs::diagnostics::export_session(data, directory);
        result.session_file = directory / "session.json";
    } catch (...) {
        // Preserve the original exception even if diagnostics could not be saved.
    }
    return result;
}
} // namespace tajs::platform::diagnostics
