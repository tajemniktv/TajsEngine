#include "application/commands.h"
#include "application/profiling.h"
#include "engine/core/diagnostics/diagnostics.h"
#include "engine/core/diagnostics/session.h"
#include "engine/core/document_json.h"
#include "engine/platform/diagnostics/clock.h"
#include "engine/platform/diagnostics/process_metrics.h"

#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace {
int measure_overhead(std::wstring_view mode, std::wstring_view workload) {
    using namespace tajs::diagnostics;
    bool const native = mode == L"native" || mode == L"tracy";
    bool const connected = mode == L"tracy";
    bool const publish_frame = workload == L"cpu_scope_and_frame";
    if (!publish_frame && workload != L"cpu_scope_pair")
        throw std::invalid_argument("Unknown CPU observer workload.");
    if (mode != L"control" && !native)
        throw std::invalid_argument("Overhead mode must be control, native or tracy.");
    if (!tajs::platform::diagnostics::install_native_clock())
        throw std::runtime_error("Could not install the native diagnostics clock");
    Settings settings;
    settings.enabled = native;
    settings.tracy_cpu = connected;
    settings.measure_observer_cost = native;
    // Time the same explicit drain in every condition, with no background collector.
    Recorder                                       source(settings);
    std::optional<tajs::application::TracyRuntime> runtime;
    if (connected) {
        if (!tracy_compiled())
            throw std::runtime_error("Connected measurement requires a Tracy-enabled build.");
        runtime.emplace();
        for (auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
             !tracy_connected() && std::chrono::steady_clock::now() < deadline;)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        if (!tracy_connected())
            throw std::runtime_error("Connect a matching Tracy capture client within 15 seconds.");
    }
    auto const                           epoch = tracy_connection_generation();
    constexpr unsigned                   operations = 1024;
    constexpr unsigned                   measured_batches = 25;
    constexpr unsigned                   warmup_batches = 5;
    std::array<double, measured_batches> samples{}, including_drain{};
    std::uint64_t                        checksum = 1;
    auto const                           start_process = tajs::platform::ProcessMetricsSampler{}.sample();
    auto const                           start_stats = source.statistics();
    for (unsigned batch = 0; batch < warmup_batches + measured_batches; ++batch) {
        auto const start = now();
        for (unsigned index = 0; index < operations; ++index) {
            auto const begin = publish_frame ? now() : 0;
            {
#if defined(TAJS_TRACY_ENABLED)
                ZoneNamedN(observer_zone, "Probe.ObserverWork", source.tracy_enabled());
#endif
                Scope scope("Probe.ObserverWork", Category::General, 0, EventKind::CpuSpan, &source);
                checksum = (checksum ^ (index + 1U)) * 1099511628211ULL;
            }
            if (publish_frame) {
                FrameSummary frame;
                frame.id = next_id();
                frame.kind = FrameKind::Editor;
                frame.begin = begin;
                frame.end = now();
                source.publish(frame);
#if defined(TAJS_TRACY_ENABLED)
                if (source.tracy_enabled()) {
                    tracy::Profiler::SendFrameMark(nullptr);
                }
#endif
            }
        }
        auto const produced = now();
        // Drain through the normal recorder consumer without allocating/copying a snapshot.
        // Control also clears its empty history so the batch has the same boundaries.
        source.clear();
        auto const drained = now();
        if (connected && (!tracy_connected() || tracy_connection_generation() != epoch))
            throw std::runtime_error("Tracy disconnected or reconnected during measurement.");
        if (batch >= warmup_batches) {
            samples[batch - warmup_batches] = milliseconds(start, produced) * 1.0e6 / operations;
            including_drain[batch - warmup_batches] = milliseconds(start, drained) * 1.0e6 / operations;
        }
    }
    auto const              end_stats = source.statistics();
    constexpr std::uint64_t total = operations * (warmup_batches + measured_batches);
    if (end_stats.collector_interval_ms != 0 || end_stats.event_queue_overflows != start_stats.event_queue_overflows ||
        end_stats.frame_queue_overflows != start_stats.frame_queue_overflows ||
        end_stats.events_published - start_stats.events_published != (native ? 2 * total : 0) ||
        end_stats.frames_published - start_stats.frames_published != (native && publish_frame ? total : 0))
        throw std::runtime_error("Unexpected collection mode or lost publications during measurement.");
    auto const                      end_process = tajs::platform::ProcessMetricsSampler{}.sample();
    auto const                      storage = source.storage();
    tajs::document_json::Json const result{{"workload", publish_frame ? "cpu_scope_and_frame" : "cpu_scope_pair"},
                                           {"mode", connected ? "tracy"
                                                    : native  ? "native"
                                                              : "control"},
                                           {"iterations_per_batch", operations},
                                           {"warmup_batches", warmup_batches},
                                           {"native_collection", "synchronous"},
                                           {"producer_ns_per_iteration", samples},
                                           {"including_drain_ns_per_iteration", including_drain},
                                           {"checksum", checksum},
                                           {"tracy_connected", connected},
                                           {"tracy_connection_generation", epoch},
                                           {"recorder_requested_bytes",
                                            {{"implementation", storage.implementation_bytes},
                                             {"history_live", storage.history_live_bytes},
                                             {"history_peak", storage.history_peak_bytes},
                                             {"history_allocations", storage.history_allocations}}},
                                           {"process_memory",
                                            {{"valid", start_process.memory_valid && end_process.memory_valid},
                                             {"start_private_commit_bytes", start_process.private_commit_bytes},
                                             {"end_private_commit_bytes", end_process.private_commit_bytes},
                                             {"peak_working_set_bytes", end_process.peak_working_set_bytes}}}};
    std::cout << result.dump(2) << '\n';
    return 0;
}

void validate_capture(tajs::diagnostics::SessionData const& data, unsigned accepted_frames) {
    using namespace tajs::diagnostics;
    constexpr unsigned expected = 600;
    if (accepted_frames != expected || data.frames.size() != expected || !data.complete || data.truncated || data.dropped_events != 0 ||
        data.dropped_frames != 0) {
        throw std::runtime_error("The CPU probe must retain all 600 frames in a complete, untruncated capture with no losses");
    }
    for (auto const* key : {"pending_event_reservations", "pending_frame_reservations"}) {
        auto const pending = data.manifest.metadata.find(key);
        if (pending == data.manifest.metadata.end() || pending->second != "0") {
            throw std::runtime_error("The CPU probe final publication cut was not fully drained");
        }
    }
    auto const& first = data.statistics_begin;
    auto const& last = data.statistics_end;
    if (last.contention_drops != first.contention_drops || last.event_contention_drops != first.event_contention_drops ||
        last.frame_contention_drops != first.frame_contention_drops || last.event_queue_overflows != first.event_queue_overflows ||
        last.frame_queue_overflows != first.frame_queue_overflows || last.events_overwritten != first.events_overwritten ||
        last.frames_overwritten != first.frames_overwritten || last.text_truncations != first.text_truncations) {
        throw std::runtime_error("The CPU probe recorded producer losses or history eviction within its bounded workload");
    }
    std::unordered_set<Id> frame_ids;
    std::uint64_t          previous_sequence = 0;
    for (auto const& frame : data.frames) {
        if (frame.kind != FrameKind::Editor || frame.status != Status::Valid || frame.generated || frame.reused_image || frame.id == 0 ||
            !frame_ids.insert(frame.id).second || frame.sequence <= previous_sequence ||
            (previous_sequence != 0 && frame.sequence != previous_sequence + 1)) {
            throw std::runtime_error("Probe frame identity, validity or contiguous publication order is incorrect");
        }
        previous_sequence = frame.sequence;
    }
    std::unordered_map<Id, unsigned> work, waits;
    std::array<unsigned, expected>   sequences{};
    unsigned                         counters = 0;
    previous_sequence = 0;
    for (auto const& event : data.events) {
        if (event.sequence <= previous_sequence) {
            throw std::runtime_error("Probe event publication sequence is duplicated or out of order");
        }
        previous_sequence = event.sequence;
        auto const label = std::string_view(event.label.data());
        if (label == "Probe.Sequence") {
            if (event.kind != EventKind::Counter || event.status != Status::Valid || !std::isfinite(event.value) || event.value < 0 ||
                event.value >= expected || event.value != static_cast<unsigned>(event.value)) {
                throw std::runtime_error("Invalid functional probe sequence counter");
            }
            ++sequences[static_cast<unsigned>(event.value)];
            ++counters;
        } else if (label == "Probe.CpuWork" || label == "Probe.Sleep") {
            bool const waiting = label == "Probe.Sleep";
            // Pending endpoints remain boundary-marked in the session format;
            // their matching completed endpoint proves full scope coverage.
            if (event.kind != (waiting ? EventKind::CpuWait : EventKind::CpuSpan) ||
                (event.status == Status::Valid && event.boundary_truncated) || event.id == 0 ||
                (event.status != Status::Pending && event.status != Status::Valid)) {
                throw std::runtime_error("Invalid or incomplete functional probe CPU scope");
            }
            auto&          phases = (waiting ? waits : work)[event.id];
            unsigned const phase = event.status == Status::Pending ? 1U : 2U;
            if ((phases & phase) != 0)
                throw std::runtime_error("Duplicate functional probe scope phase");
            if (phase == 2U && phases != 1U)
                throw std::runtime_error("Functional probe scope completed before its pending endpoint");
            phases |= phase;
        }
    }
    if (counters != expected || work.size() != expected || waits.size() != expected) {
        throw std::runtime_error("Expected 600 work scopes, 600 wait scopes, and 600 sequence counters");
    }
    for (auto count : sequences)
        if (count != 1)
            throw std::runtime_error("Missing or duplicated functional probe sequence counter");
    for (auto const& [id, phases] : work) {
        static_cast<void>(id);
        if (phases != 3)
            throw std::runtime_error("Missing functional probe work scope endpoint");
    }
    for (auto const& [id, phases] : waits) {
        static_cast<void>(id);
        if (phases != 3)
            throw std::runtime_error("Missing functional probe wait scope endpoint");
    }
}
}

// CPU-only integration fixture. It never constructs a graphics device. Used to
// qualify Tracy handshake/zones and native session output while a GPU job runs.
int tajs::application::run_diagnostics_probe(int argc, wchar_t** argv) {
    try {
        if ((argc == 3 || argc == 4) && std::wstring_view(argv[1]) == L"--overhead")
            return measure_overhead(argv[2], argc == 4 ? std::wstring_view(argv[3]) : L"cpu_scope_pair");
        if (argc != 2) {
            std::cerr << "Usage: TajsEngine --diagnostics-probe NEW_SESSION_DIRECTORY\n"
                         "       TajsEngine --diagnostics-probe --overhead {control|native|tracy} [cpu_scope_pair|cpu_scope_and_frame]\n";
            return 2;
        }
        TracyRuntime tracy;
        if (!tajs::platform::diagnostics::install_native_clock()) {
            throw std::runtime_error("Could not install the native diagnostics clock");
        }
        tajs::diagnostics::name_thread("DiagnosticsProbe");
        auto&                             recorder = tajs::diagnostics::recorder();
        auto&                             sessions = tajs::diagnostics::sessions();
        tajs::diagnostics::SessionRequest request;
        request.directory = std::filesystem::path(argv[1]);
        request.manifest.session_name = "CPU-only functional probe";
        request.manifest.metadata["purpose"] = "Trace integration qualification; no performance baseline";
        request.manifest.workload["scene"] = "none";
        if (!sessions.start(std::move(request))) {
            throw std::runtime_error("Could not start probe session");
        }
        bool     connected = false;
        unsigned accepted_frames = 0;
        for (unsigned frame = 0; frame < 600; ++frame) {
            auto begin = tajs::diagnostics::now();
            {
                TAJS_PROFILE_SCOPE_CATEGORY("Probe.CpuWork", tajs::diagnostics::Category::Editor);
                tajs::diagnostics::counter("Probe.Sequence", frame, "count");
                {
                    TAJS_PROFILE_WAIT("Probe.Sleep");
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
            }
            tajs::diagnostics::FrameSummary summary;
            summary.id = tajs::diagnostics::next_id();
            summary.kind = tajs::diagnostics::FrameKind::Editor;
            summary.begin = begin;
            summary.end = tajs::diagnostics::now();
            summary.cpu_elapsed_ms = tajs::diagnostics::milliseconds(begin, summary.end);
            if (recorder.publish(summary)) {
                ++accepted_frames;
            }
            tajs::diagnostics::frame_mark();
            connected |= tajs::diagnostics::tracy_connected();
        }
        sessions.stop();
        sessions.wait();
        auto progress = sessions.progress();
        if (progress.state != tajs::diagnostics::SessionState::Complete) {
            throw std::runtime_error(progress.error);
        }
        auto process = tajs::platform::ProcessMetricsSampler{}.sample();
        if (!process.memory_valid || process.private_commit_bytes == 0) {
            throw std::runtime_error("Process memory metrics unavailable");
        }
        auto data = tajs::diagnostics::read_session(progress.directory);
        validate_capture(data, accepted_frames);
        std::cout << "events=" << data.events.size() << " frames=" << data.frames.size()
                  << " tracy_compiled=" << tajs::diagnostics::tracy_compiled() << " tracy_connected=" << connected << '\n';
        return 0;
    } catch (std::exception const& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
