#include "engine/platform/diagnostics/failure_bundle.h"
#include "engine/core/diagnostics/session.h"
#include "engine/platform/diagnostics/process_metrics.h"

#include <algorithm>

namespace tajs::platform::diagnostics {
bool write_failure_bundle(std::filesystem::path const& directory, std::string_view error) noexcept {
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
        tajs::diagnostics::export_session(data, directory);
        return true;
    } catch (...) {
        return false;
    }
}
} // namespace tajs::platform::diagnostics
