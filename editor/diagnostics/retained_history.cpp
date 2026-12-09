#include "editor/diagnostics/retained_history.h"

#include <algorithm>
#include <cstddef>
#include <utility>

namespace tajs::editor {
namespace {
template <typename Records> std::size_t trim_history(Records& records, std::size_t limit) {
    auto const removed = records.size() > limit ? records.size() - limit : 0;
    if (removed != 0) {
        records.erase(records.begin(), records.begin() + static_cast<std::ptrdiff_t>(removed));
    }
    return removed;
}
}

diagnostics::SessionData retained_history(diagnostics::Snapshot snapshot, diagnostics::CaptureManifest manifest, bool startup) {
    diagnostics::SessionData data;
    data.id = diagnostics::next_id();
    data.manifest = std::move(manifest);
    data.manifest.session_name = startup ? "Retained startup history" : "Retained diagnostics history";
    data.settings = snapshot.settings;
    data.clock_name = snapshot.clock.name;
    data.clock_domain = snapshot.clock.domain;
    data.clock_frequency = snapshot.clock.frequency;
    data.end = snapshot.captured_at;
    data.trigger = data.end;
    data.statistics_end = snapshot.statistics;
    data.events = std::move(snapshot.events);
    if (startup) {
        std::erase_if(data.events, [](auto const& event) { return event.category != diagnostics::Category::Startup; });
    } else {
        data.frames = std::move(snapshot.frames);
    }
    data.dropped_events = trim_history(data.events, data.settings.capture_event_limit) + snapshot.statistics.events_overwritten +
                          snapshot.statistics.event_contention_drops + snapshot.statistics.event_queue_overflows;
    data.dropped_frames = trim_history(data.frames, data.settings.capture_frame_limit) + snapshot.statistics.frames_overwritten +
                          snapshot.statistics.frame_contention_drops + snapshot.statistics.frame_queue_overflows;
    data.begin = data.end;
    for (auto const& event : data.events) {
        data.begin = std::min(data.begin, event.begin);
    }
    for (auto const& frame : data.frames) {
        data.begin = std::min(data.begin, frame.begin);
    }
    for (auto& event : data.events) {
        if (event.status == diagnostics::Status::Pending || event.begin < data.begin || event.end > data.end) {
            event.boundary_truncated = true;
        }
    }
    data.truncated = data.dropped_events != 0 || data.dropped_frames != 0;
    auto const pending_events = snapshot.publication_cut.event_sequence > snapshot.event_cursor
                                    ? snapshot.publication_cut.event_sequence - snapshot.event_cursor
                                    : 0;
    auto const pending_frames = snapshot.publication_cut.frame_sequence > snapshot.frame_cursor
                                    ? snapshot.publication_cut.frame_sequence - snapshot.frame_cursor
                                    : 0;
    data.manifest.metadata["pending_event_reservations"] = std::to_string(pending_events);
    data.manifest.metadata["pending_frame_reservations"] = std::to_string(pending_frames);
    data.complete = pending_events == 0 && pending_frames == 0;
    data.truncated |= !data.complete;
    data.coarse_pre_trigger = true;
    data.manifest.instrumentation["history_coverage"] =
        "Retained bounded records; lifetime producer losses, overwritten history and export cap truncation are disclosed";
    if (startup) {
        data.manifest.workload["phase"] = "retained_startup_history";
        data.manifest.workload["scene"] = "unknown";
        data.manifest.workload.erase("camera");
        data.manifest.workload.erase("settings");
        data.manifest.workload.erase("extent");
        data.manifest.metadata["workload_scope"] =
            "Historical startup events; current project is export-time context, not a reconstructed startup workload";
    }
    return data;
}
} // namespace tajs::editor
