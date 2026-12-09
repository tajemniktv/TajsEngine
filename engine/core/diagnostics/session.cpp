#include "engine/core/diagnostics/session.h"
#include "engine/core/diagnostics/capture_boundary.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace tajs::diagnostics {
namespace {
Tick ticks_for_ms(std::uint32_t milliseconds, std::uint64_t frequency) {
    auto const result = static_cast<long double>(milliseconds) * static_cast<long double>(frequency) / 1000.0L;
    if (result > static_cast<long double>(std::numeric_limits<Tick>::max())) {
        throw std::invalid_argument("Capture window exceeds the clock range.");
    }
    return static_cast<Tick>(result);
}
Tick saturated_add(Tick left, Tick right) noexcept {
    return left > std::numeric_limits<Tick>::max() - right ? std::numeric_limits<Tick>::max() : left + right;
}
bool busy(SessionState state) noexcept {
    return state == SessionState::Recording || state == SessionState::PostTrigger || state == SessionState::Exporting;
}
} // namespace

struct SessionRecorder::Impl {
    explicit Impl(Recorder& value) : source(value) {}
    Recorder&               source;
    mutable std::mutex      mutex;
    std::condition_variable wake;
    std::thread             worker;
    SessionProgress         progress;
    bool                    stop_requested = false;
    Tick                    stop_at = 0;
    PublicationCut          stop_cut;

    void collect(SessionData& data, Snapshot const& snapshot, std::uint64_t& event_cursor, std::uint64_t& frame_cursor, bool initial,
                 Tick cutoff, PublicationCut const* publication_limit = nullptr) {
        if (!initial) {
            auto const event_losses = snapshot.statistics.event_contention_drops - data.statistics_end.event_contention_drops +
                                      snapshot.statistics.event_queue_overflows - data.statistics_end.event_queue_overflows;
            auto const frame_losses = snapshot.statistics.frame_contention_drops - data.statistics_end.frame_contention_drops +
                                      snapshot.statistics.frame_queue_overflows - data.statistics_end.frame_queue_overflows;
            data.dropped_events += event_losses;
            data.dropped_frames += frame_losses;
            data.truncated |= event_losses != 0 || frame_losses != 0;
        }
        if (!initial && snapshot.statistics.configuration_generation != data.statistics_begin.configuration_generation) {
            data.truncated = true;
        }
        if (!snapshot.events.empty()) {
            auto const first = snapshot.events.front().sequence;
            auto const missing_end = publication_limit ? std::min(first - 1, publication_limit->event_sequence) : first - 1;
            if (!initial && missing_end > event_cursor) {
                data.dropped_events += missing_end - event_cursor;
                data.truncated = true;
            }
        }
        for (auto event : snapshot.events) {
            event_cursor = std::max(event_cursor, event.sequence);
            if (event.end < data.begin || event.begin > cutoff ||
                (publication_limit && event.sequence > publication_limit->event_sequence)) {
                continue;
            }
            if (event.begin < data.begin || event.end > cutoff) {
                event.boundary_truncated = true;
            }
            if (data.events.size() < data.settings.capture_event_limit) {
                data.events.push_back(event);
            } else {
                ++data.dropped_events;
                data.truncated = true;
            }
        }
        if (!snapshot.frames.empty()) {
            auto const first = snapshot.frames.front().sequence;
            auto const missing_end = publication_limit ? std::min(first - 1, publication_limit->frame_sequence) : first - 1;
            if (!initial && missing_end > frame_cursor) {
                data.dropped_frames += missing_end - frame_cursor;
                data.truncated = true;
            }
        }
        for (auto const& frame : snapshot.frames) {
            frame_cursor = std::max(frame_cursor, frame.sequence);
            if (frame.end < data.begin || frame.begin > cutoff ||
                (publication_limit && frame.sequence > publication_limit->frame_sequence)) {
                continue;
            }
            if (data.frames.size() < data.settings.capture_frame_limit) {
                data.frames.push_back(frame);
            } else {
                ++data.dropped_frames;
                data.truncated = true;
            }
        }
        event_cursor = std::max(event_cursor, snapshot.event_cursor);
        frame_cursor = std::max(frame_cursor, snapshot.frame_cursor);
        data.statistics_end = snapshot.statistics;
    }

    void run(SessionRequest request, SessionData data, Snapshot initial, Tick deadline, std::uint64_t connection_generation,
             bool connected_at_start) noexcept {
        try {
            bool connection_changed = false;
            auto observe_tracy_connection = [&] {
                auto const generation = tracy_connection_generation();
                auto const connected = tracy_connected();
                connection_changed |= generation != connection_generation || connected != connected_at_start;
                data.manifest.metadata["tracy_connection_generation_last"] = std::to_string(generation);
                data.manifest.instrumentation["tracy_connection_changed"] = connection_changed ? "true" : "false";
            };
            std::uint64_t event_cursor = 0;
            std::uint64_t frame_cursor = 0;
            data.events.reserve(std::min<std::uint32_t>(data.settings.capture_event_limit, 16384));
            data.frames.reserve(std::min<std::uint32_t>(data.settings.capture_frame_limit, 4096));
            collect(data, initial, event_cursor, frame_cursor, true, initial.captured_at);
            // A cleared ring retains monotonic publication counters. Establish
            // the start cursor even when no earlier records remain in history.
            event_cursor = std::max(event_cursor, initial.event_cursor);
            frame_cursor = std::max(frame_cursor, initial.frame_cursor);
            if (request.enrich_manifest) {
                data.manifest.instrumentation["identity_io_during_capture"] = "true";
                data.manifest.metadata["identity_observation_begin_ticks"] = std::to_string(now());
                request.enrich_manifest(data.manifest);
                data.manifest.metadata["identity_observation_end_ticks"] = std::to_string(now());
            }
            PublicationCut              final_cut;
            detail::PendingPublications pending;
            for (;;) {
                Tick cutoff = std::numeric_limits<Tick>::max();
                bool done = false;
                {
                    std::unique_lock lock(mutex);
                    wake.wait_for(lock, std::chrono::milliseconds(25), [this] { return stop_requested; });
                    auto const time = now();
                    done = stop_requested || (deadline != 0 && time >= deadline);
                    if (done) {
                        cutoff = stop_requested ? stop_at : deadline;
                        final_cut = stop_requested ? stop_cut : source.publication_cut();
                        if (deadline != 0) {
                            cutoff = std::min(cutoff, deadline);
                        }
                    }
                }
                if (done) {
                    pending = detail::drain_publication_cut(
                        final_cut, [&] { return source.snapshot(event_cursor, frame_cursor); },
                        [&](Snapshot const& snapshot) { collect(data, snapshot, event_cursor, frame_cursor, false, cutoff, &final_cut); });
                    data.complete = pending.events == 0 && pending.frames == 0;
                    data.truncated |= !data.complete;
                    data.manifest.metadata["pending_event_reservations"] = std::to_string(pending.events);
                    data.manifest.metadata["pending_frame_reservations"] = std::to_string(pending.frames);
                    data.manifest.metadata["stop_event_reservation_cut"] = std::to_string(final_cut.event_sequence);
                    data.manifest.metadata["stop_frame_reservation_cut"] = std::to_string(final_cut.frame_sequence);
                    data.manifest.instrumentation["final_publication_grace_ms"] = "100";
                    data.manifest.instrumentation["native_loss_attribution"] =
                        "queue-overflow deltas cover collector observations including final grace; capture-boundary attribution is conservative";
                } else {
                    auto snapshot = source.snapshot(event_cursor, frame_cursor);
                    collect(data, snapshot, event_cursor, frame_cursor, false, cutoff);
                }
                observe_tracy_connection();
                {
                    std::lock_guard lock(mutex);
                    progress.event_count = data.events.size();
                    progress.frame_count = data.frames.size();
                    progress.dropped_events = data.dropped_events;
                    progress.dropped_frames = data.dropped_frames;
                    progress.truncated = data.truncated;
                    if (done) {
                        data.end = cutoff;
                        progress.end = cutoff;
                        progress.state = SessionState::Exporting;
                    }
                }
                if (done) {
                    break;
                }
            }
            // A stop can race the preceding normal collector read. Remove any
            // later reservation/time observation already copied by that read.
            std::erase_if(data.events,
                          [&](Event const& event) { return event.sequence > final_cut.event_sequence || event.begin > data.end; });
            std::erase_if(data.frames,
                          [&](FrameSummary const& frame) { return frame.sequence > final_cut.frame_sequence || frame.begin > data.end; });
            // Pending scope starts remain explicit evidence of incomplete coverage;
            // a finished scope with the same ID is its completed counterpart.
            for (auto& event : data.events) {
                if (event.status == Status::Pending || event.begin < data.begin || event.end > data.end) {
                    event.boundary_truncated = true;
                }
            }
            data.manifest.instrumentation["native_trace"] = "bounded coarse events; not a Tracy trace";
            data.manifest.instrumentation["pre_trigger_coverage"] =
                data.coarse_pre_trigger ? "coarse only, bounded by ring capacity" : "none";
            data.manifest.instrumentation["tracy_compiled"] = tracy_compiled() ? "true" : "false";
            data.manifest.instrumentation["tracy_connected_at_export"] = tracy_connected() ? "true" : "false";
            if (request.finalize_manifest) {
                request.finalize_manifest(data.manifest, CaptureWindow{data.begin, data.end, data.frames});
            }
            observe_tracy_connection();
            export_session(data, request.directory);
            std::lock_guard lock(mutex);
            progress.event_count = data.events.size();
            progress.frame_count = data.frames.size();
            progress.state = data.complete ? SessionState::Complete : SessionState::Failed;
            if (!data.complete) {
                progress.error =
                    "Capture retained as incomplete: pre-stop producer reservations remain after the 100ms collector grace. Inspect with --allow-incomplete.";
            }
        } catch (std::exception const& error) {
            std::lock_guard lock(mutex);
            progress.state = SessionState::Failed;
            progress.error = error.what();
        } catch (...) {
            std::lock_guard lock(mutex);
            progress.state = SessionState::Failed;
            progress.error = "Unknown capture worker failure.";
        }
        wake.notify_all();
    }
};

SessionRecorder::SessionRecorder(Recorder& source) : impl_(std::make_unique<Impl>(source)) {}
SessionRecorder::~SessionRecorder() {
    stop();
    wait();
}
bool SessionRecorder::start(SessionRequest request, std::string* error) {
    try {
        {
            std::lock_guard lock(impl_->mutex);
            if (busy(impl_->progress.state)) {
                throw std::logic_error("A diagnostics session is already recording or exporting.");
            }
        }
        if (impl_->worker.joinable()) {
            impl_->worker.join();
        }
        if (request.directory.empty() || std::filesystem::exists(request.directory)) {
            throw std::invalid_argument("Capture directory must be a new, nonempty path.");
        }
        if (request.duration_ms > 86400000 || request.pre_trigger_ms > 600000 || request.post_trigger_ms > 600000) {
            throw std::invalid_argument("Capture duration/window exceeds the supported bound.");
        }
        auto const connection_generation = tracy_connection_generation();
        auto const connected_at_start = tracy_connected();
        auto       initial = impl_->source.snapshot();
        if (!initial.settings.enabled) {
            throw std::logic_error("Enable native diagnostics before recording a session.");
        }
        SessionData data;
        data.id = next_id();
        data.manifest = request.manifest;
        data.manifest.metadata["tracy_connection_generation_start"] = std::to_string(connection_generation);
        data.manifest.instrumentation["tracy_connected_at_start"] = connected_at_start ? "true" : "false";
        data.manifest.instrumentation["tracy_connection_changed"] = "false";
        data.manifest.instrumentation["native_background_collection"] = initial.statistics.background_collection ? "true" : "false";
        data.manifest.instrumentation["native_collector_interval_ms"] = std::to_string(initial.statistics.collector_interval_ms);
        data.manifest.instrumentation["native_event_staging_capacity"] = std::to_string(initial.statistics.event_staging_capacity);
        data.manifest.instrumentation["native_frame_staging_capacity"] = std::to_string(initial.statistics.frame_staging_capacity);
        data.settings = initial.settings;
        data.clock_frequency = initial.clock.frequency;
        data.clock_domain = initial.clock.domain;
        data.clock_name = initial.clock.name;
        data.trigger = initial.captured_at;
        data.begin = data.trigger;
        data.statistics_begin = initial.statistics;
        data.coarse_pre_trigger = request.include_pre_trigger;
        if (request.include_pre_trigger) {
            if (initial.statistics.event_queue_overflows != 0 || initial.statistics.frame_queue_overflows != 0 ||
                initial.statistics.contention_drops != 0) {
                data.truncated = true;
                data.manifest.instrumentation["pre_trigger_producer_coverage"] =
                    "earlier producer losses exist; their overlap with the requested pre-trigger window is unknown";
            }
            auto const pre_ms = request.pre_trigger_ms ? request.pre_trigger_ms : initial.settings.pre_trigger_ms;
            auto const interval = ticks_for_ms(pre_ms, data.clock_frequency);
            data.begin = data.trigger > interval ? data.trigger - interval : 0;
            data.manifest.instrumentation["pre_trigger_requested_ms"] = std::to_string(pre_ms);
            if (!initial.events.empty()) {
                auto const oldest = std::min_element(initial.events.begin(), initial.events.end(), [](auto const& left, auto const& right) {
                                        return left.begin < right.begin;
                                    })->begin;
                data.manifest.metadata["oldest_retained_event_tick_at_trigger"] = std::to_string(oldest);
                if (oldest > data.begin && initial.statistics.events_overwritten != 0) {
                    data.truncated = true;
                    data.manifest.instrumentation["pre_trigger_event_coverage"] =
                        "requested window may predate retained ring; missing count unknown";
                }
            }
            if (!initial.frames.empty() && initial.frames.front().begin > data.begin && initial.statistics.frames_overwritten != 0) {
                data.truncated = true;
                data.manifest.instrumentation["pre_trigger_frame_coverage"] =
                    "requested window may predate retained ring; missing count unknown";
            }
        }
        Tick deadline = 0;
        if (request.duration_ms != 0) {
            deadline = saturated_add(data.trigger, ticks_for_ms(request.duration_ms, data.clock_frequency));
        }
        {
            std::lock_guard lock(impl_->mutex);
            impl_->stop_requested = false;
            impl_->stop_at = 0;
            impl_->stop_cut = {};
            impl_->progress = {};
            impl_->progress.state = request.include_pre_trigger ? SessionState::PostTrigger : SessionState::Recording;
            impl_->progress.session_id = data.id;
            impl_->progress.begin = data.begin;
            impl_->progress.directory = request.directory;
        }
        try {
            impl_->worker = std::thread([implementation = impl_.get(), request = std::move(request), data = std::move(data),
                                         initial = std::move(initial), deadline, connection_generation, connected_at_start]() mutable {
                implementation->run(std::move(request), std::move(data), std::move(initial), deadline, connection_generation,
                                    connected_at_start);
            });
        } catch (...) {
            std::lock_guard lock(impl_->mutex);
            impl_->progress.state = SessionState::Failed;
            impl_->progress.error = "Unable to create the diagnostics export worker.";
            throw;
        }
        return true;
    } catch (std::exception const& failure) {
        if (error) {
            *error = failure.what();
        }
        return false;
    }
}
bool SessionRecorder::trigger(SessionRequest request, std::string* error) {
    request.include_pre_trigger = true;
    if (request.duration_ms == 0) {
        request.duration_ms = request.post_trigger_ms ? request.post_trigger_ms : impl_->source.settings().post_trigger_ms;
        // A zero post window still records a bounded trigger instant, never an endless capture.
        if (request.duration_ms == 0) {
            request.duration_ms = 1;
        }
    }
    return start(std::move(request), error);
}
void SessionRecorder::stop() noexcept {
    try {
        std::lock_guard lock(impl_->mutex);
        if (impl_->progress.state == SessionState::Recording || impl_->progress.state == SessionState::PostTrigger) {
            if (!impl_->stop_requested) {
                impl_->stop_cut = impl_->source.publication_cut();
                impl_->stop_at = impl_->stop_cut.captured_at;
            }
            impl_->stop_requested = true;
            impl_->wake.notify_all();
        }
    } catch (...) {
    }
}
SessionProgress SessionRecorder::progress() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->progress;
}
void SessionRecorder::wait() {
    if (impl_->worker.joinable()) {
        impl_->worker.join();
    }
}
SessionRecorder& sessions() {
    static SessionRecorder instance(recorder());
    return instance;
}
std::string_view session_state_name(SessionState state) noexcept {
    constexpr std::array names{"idle", "recording", "post_trigger", "exporting", "complete", "failed"};
    auto const           index = static_cast<std::size_t>(state);
    return index < names.size() ? names[index] : "failed";
}
} // namespace tajs::diagnostics
