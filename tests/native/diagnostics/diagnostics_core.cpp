#include "tests/support/environment.h"
#include "engine/core/diagnostics/diagnostics.h"
#include "engine/core/diagnostics/session.h"
#include "engine/core/diagnostics/session_json.h"
#include "engine/core/diagnostics/capture_boundary.h"
#include "engine/core/diagnostics/staging_queue.h"

#include <algorithm>
#include <atomic>
#include <barrier>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <limits>
#include <latch>
#include <stdexcept>
#include <thread>

namespace {
using namespace tajs::diagnostics;
using session_json::Json;
std::atomic<Tick> test_clock{1'000'000};
Tick clock_read() noexcept { return test_clock.fetch_add(10); }
using tajs::test::require;
template <typename Function> void rejects(Function&& action, char const* message) {
    try {
        action();
    } catch (std::exception const&) {
        return;
    }
    throw std::runtime_error(message);
}
std::string read_text(std::filesystem::path const& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}
void write_text(std::filesystem::path const& path, std::string const& text) { std::ofstream(path, std::ios::binary) << text; }

void recorder_contract() {
    Settings settings;
    settings.event_capacity = 32;
    settings.frame_capacity = 16;
    Recorder source(settings);
    for (unsigned index = 0; index != 50; ++index) {
        source.publish(make_event(EventKind::Instant, Category::Editor, "ordered"));
    }
    auto history = source.snapshot();
    require(history.events.size() == 32 && history.events.front().sequence == 19 && history.events.back().sequence == 50,
            "Bounded ring must preserve publication order after wraparound.");
    require(history.statistics.events_overwritten == 18, "Overwrite count must reflect evicted records.");
    settings.event_capacity = 16;
    source.configure(settings);
    history = source.snapshot();
    require(history.events.size() == 16 && history.events.front().sequence == 35 && history.statistics.events_overwritten == 34,
            "Reconfiguration preserves startup/recent history and accounts for shrink evictions.");
    require(source.snapshot(49).events.size() == 1, "Incremental read cursor is exclusive.");
    settings.enabled = false;
    source.configure(settings);
    require(!source.publish(make_event(EventKind::Instant, Category::General, "disabled")) && source.snapshot().events.size() == 16,
            "Disabled publishing must not mutate retained history.");
    settings.enabled = true;
    source.configure(settings);
    source.clear();
    Id parent = 0;
    {
        Scope outer("outer", Category::Editor, 7, EventKind::CpuSpan, &source);
        parent = outer.id();
        Scope inner("wait", Category::Wait, 9, EventKind::CpuWait, &source);
    }
    history = source.snapshot();
    require(history.events.size() == 4 && history.events[0].status == Status::Pending && history.events[1].parent_id == parent &&
                history.events[2].status == Status::Valid && history.events[2].kind == EventKind::CpuWait && history.events[3].id == parent,
            "Nested scopes retain parents, pending starts, completed scopes and wait semantics.");
    auto long_event = make_event(EventKind::Diagnostic, Category::General, std::string(512, 'x'));
    source.publish(long_event);
    require(source.snapshot().events.back().text_truncated && source.statistics().text_truncations == 1,
            "Fixed payload truncation must be explicit.");
    auto utf8_event =
        make_event(EventKind::Diagnostic, Category::Asset, std::string(94, 'x') + "\xc4\x85", std::string(254, 'y') + "\xf0\x9f\x98\x80");
    source.publish(utf8_event);
    auto utf8_copy = source.snapshot().events.back();
    auto utf8_json = session_json::encode(utf8_copy).dump();
    auto utf8_read = session_json::decode_event(Json::parse(utf8_json));
    require(utf8_read.text_truncated && std::string_view(utf8_read.label.data()).size() == 94 &&
                std::string_view(utf8_read.detail.data()).size() == 254,
            "Bounded Polish/emoji text must remain valid UTF-8 through strict native JSON export.");
    auto invalid = make_event(EventKind::Counter, Category::General, "nan");
    invalid.value = std::numeric_limits<double>::quiet_NaN();
    source.publish(invalid);
    require(source.snapshot().events.back().status == Status::Error, "Nonfinite input must be an error, never a valid zero.");
    auto reversed_event = make_event(EventKind::Diagnostic, Category::General, "reversed");
    reversed_event.end = reversed_event.begin - 1;
    source.publish(reversed_event);
    auto repaired_event = session_json::decode_event(session_json::encode(source.snapshot().events.back()));
    require(repaired_event.status == Status::Error && repaired_event.end == repaired_event.begin,
            "Erroneous event intervals remain inspectable through strict session decoding.");
    FrameSummary reversed_frame;
    reversed_frame.begin = now();
    reversed_frame.end = reversed_frame.begin - 1;
    source.publish(reversed_frame);
    auto repaired_frame = session_json::decode_frame(session_json::encode(source.snapshot().frames.back()));
    require(repaired_frame.status == Status::Error && repaired_frame.end == repaired_frame.begin,
            "Erroneous frame intervals remain inspectable through strict session decoding.");
    require(source.statistics().observer_calls > 0 && source.statistics().observer_ticks > 0, "Recorder self-cost must be exposed.");
    rejects(
        [&] {
            settings.event_capacity = 0;
            source.configure(settings);
        },
        "Unbounded/invalid capacity must be rejected.");
}

void concurrent_producers() {
    Settings settings;
    settings.event_capacity = 4096;
    Recorder                 source(settings);
    constexpr unsigned       producers = 4, records = 1000;
    std::vector<std::thread> threads;
    for (unsigned thread = 0; thread != producers; ++thread) {
        threads.emplace_back([&] {
            for (unsigned index = 0; index != records; ++index) {
                source.publish(make_event(EventKind::Instant, Category::General, "concurrent"));
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    auto snapshot = source.snapshot();
    require(snapshot.statistics.events_published == producers * records && snapshot.events.size() == producers * records &&
                snapshot.statistics.contention_drops == 0 && snapshot.statistics.event_queue_overflows == 0,
            "A burst within staging capacity must retain every concurrent publication without history-lock loss.");
    std::uint64_t previous = 0;
    for (auto const& event : snapshot.events) {
        require(event.sequence > previous, "Concurrent publication sequence must be monotonic.");
        previous = event.sequence;
    }
}

void staging_overflow_and_reuse() {
    Recorder source;
    for (std::size_t index = 0; index != Recorder::event_staging_capacity; ++index) {
        require(source.publish(make_event(EventKind::Instant, Category::General, "full")), "Event staging accepts its exact capacity.");
    }
    require(!source.publish(make_event(EventKind::Instant, Category::General, "overflow")), "A full staging queue rejects new records.");
    FrameSummary frame;
    frame.begin = 1;
    frame.end = 2;
    for (std::size_t index = 0; index != Recorder::frame_staging_capacity; ++index) {
        require(source.publish(frame), "Frame staging accepts its exact capacity.");
    }
    require(!source.publish(frame), "Frame staging overflow must be independent of event staging.");
    auto first = source.snapshot();
    require(first.events.size() == Recorder::event_staging_capacity && first.frames.size() == Recorder::frame_staging_capacity &&
                first.statistics.event_queue_overflows == 1 && first.statistics.frame_queue_overflows == 1 &&
                first.statistics.contention_drops == 0,
            "Overflow is bounded, attributed and never confused with history contention.");
    require(source.publish(make_event(EventKind::Instant, Category::General, "reused")) && source.publish(frame),
            "Consumed staging slots must become available again.");
    auto second = source.snapshot(first.event_cursor, first.frame_cursor);
    require(second.events.size() == 1 && second.events[0].sequence == first.event_cursor + 1 && second.frames.size() == 1 &&
                second.frames[0].sequence == first.frame_cursor + 1,
            "Rejected records do not create artificial FIFO gaps when slots wrap.");
    auto restored = session_json::decode_statistics(session_json::encode(second.statistics));
    require(restored.event_queue_overflows == 1 && restored.frame_queue_overflows == 1 &&
                restored.events_collected == second.event_cursor && restored.frames_collected == second.frame_cursor,
            "Strict statistics serialization preserves overflow and collection frontiers.");
}

void concurrent_collection_cycles() {
    constexpr unsigned producers = 4, per_cycle = 256, cycles = 12;
    Settings           settings;
    settings.event_capacity = 4096;
    settings.frame_capacity = 1024;
    Recorder                 source(settings);
    std::barrier             phase(static_cast<std::ptrdiff_t>(producers + 1));
    std::atomic<unsigned>    completed{0};
    std::atomic<unsigned>    rejected{0};
    std::vector<std::thread> workers;
    for (unsigned producer = 0; producer != producers; ++producer) {
        workers.emplace_back([&] {
            for (unsigned cycle = 0; cycle != cycles; ++cycle) {
                phase.arrive_and_wait();
                for (unsigned index = 0; index != per_cycle; ++index) {
                    if (!source.publish(make_event(EventKind::Instant, Category::General, "cycle"))) {
                        ++rejected;
                    }
                    if (index % 8 == 0) {
                        FrameSummary frame;
                        frame.begin = now();
                        frame.end = now();
                        if (!source.publish(frame)) {
                            ++rejected;
                        }
                    }
                }
                completed.fetch_add(1, std::memory_order_release);
                phase.arrive_and_wait();
            }
        });
    }
    std::vector<std::uint64_t> events, frames;
    std::uint64_t              event_cursor = 0, frame_cursor = 0;
    auto                       collect = [&] {
        auto snapshot = source.snapshot(event_cursor, frame_cursor);
        for (auto const& event : snapshot.events) {
            events.push_back(event.sequence);
        }
        for (auto const& frame : snapshot.frames) {
            frames.push_back(frame.sequence);
        }
        event_cursor = snapshot.event_cursor;
        frame_cursor = snapshot.frame_cursor;
    };
    for (unsigned cycle = 0; cycle != cycles; ++cycle) {
        if (cycle == 8) {
            source.clear();
        }
        phase.arrive_and_wait();
        if (cycle == 4) {
            settings.event_capacity = 2048;
            settings.frame_capacity = 512;
            source.configure(settings); // Producers may currently be publishing.
        }
        while (completed.load(std::memory_order_acquire) < (cycle + 1) * producers) {
            collect();
            std::this_thread::yield();
        }
        collect();
        phase.arrive_and_wait();
    }
    for (auto& worker : workers) {
        worker.join();
    }
    auto contiguous = [](auto const& records) {
        for (std::size_t index = 0; index != records.size(); ++index) {
            if (records[index] != index + 1) {
                return false;
            }
        }
        return true;
    };
    require(rejected == 0 && events.size() == producers * per_cycle * cycles && frames.size() == producers * per_cycle * cycles / 8 &&
                contiguous(events) && contiguous(frames),
            "Repeated staging reuse, concurrent snapshots and resizing preserve every accepted record in FIFO order.");
    require(source.statistics().event_queue_overflows == 0 && source.statistics().frame_queue_overflows == 0,
            "A bounded functional stream must not incur collector-induced overflow.");
}

void pending_publication_boundary() {
    detail::StagingQueue<Event, 8> queue;
    std::atomic<std::uint64_t>     accepted{0};
    std::latch                     reserved(1), resume(1);
    std::thread                    producer([&] {
        queue.push_with(Event{}, accepted, [&]() noexcept {
            reserved.count_down();
            resume.wait();
        });
    });
    reserved.wait();
    bool const           second_accepted = queue.push(Event{}, accepted);
    PublicationCut const cut{now(), queue.reserved_sequence(), 0};
    std::vector<Event>   collected;
    auto                 read = [&] {
        Snapshot snapshot;
        Event    event;
        while (queue.pop(event)) {
            snapshot.events.push_back(event);
        }
        snapshot.event_cursor = queue.consumed_sequence();
        return snapshot;
    };
    auto collect = [&](Snapshot const& snapshot) { collected.insert(collected.end(), snapshot.events.begin(), snapshot.events.end()); };
    auto stalled = detail::drain_publication_cut(cut, read, collect, std::chrono::milliseconds(0));
    resume.count_down();
    producer.join();
    auto resumed = detail::drain_publication_cut(cut, read, collect);
    require(second_accepted && cut.event_sequence == 2 && stalled.events == 2 && stalled.frames == 0 && resumed.events == 0 &&
                collected.size() == 2 && collected[0].sequence == 1 && collected[1].sequence == 2,
            "Final-cut grace distinguishes pending reservations from drops, including ready slots behind a paused producer.");

    std::latch  later_reserved(1), later_resume(1);
    std::thread later([&] {
        queue.push_with(Event{}, accepted, [&]() noexcept {
            later_reserved.count_down();
            later_resume.wait();
        });
    });
    later_reserved.wait();
    auto fixed = detail::drain_publication_cut(cut, read, collect, std::chrono::milliseconds(0));
    later_resume.count_down();
    later.join();
    require(fixed.events == 0 && queue.reserved_sequence() == 3, "A final publication cut never chases reservations made after stop.");
}

void background_history() {
    Settings settings;
    settings.event_capacity = 16;
    Recorder source(settings, true);
    for (unsigned index = 0; index != 100; ++index) {
        require(source.publish(make_event(EventKind::Instant, Category::General, "hidden UI")), "Background fixture fits staging.");
    }
    auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (source.statistics().events_collected < 100 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    require(source.statistics().events_collected == 100, // No snapshot has drained the fixture.
            "Retained history advances without a visible panel, session or control-thread snapshot.");
    auto snapshot = source.snapshot();
    require(snapshot.statistics.events_overwritten == 84 && snapshot.statistics.background_collection &&
                snapshot.statistics.collector_interval_ms == 10 && snapshot.statistics.collector_calls > 0 &&
                snapshot.events.size() == 16 && snapshot.events.front().sequence == 85 && snapshot.events.back().sequence == 100,
            "Background collection retains recent history, not the first staging-capacity records.");
}

SessionData fixture() {
    SessionData data;
    data.id = 900;
    data.clock_frequency = 1'000'000;
    data.clock_domain = 7;
    data.clock_name = "test";
    data.begin = 100;
    data.trigger = 100;
    data.end = 10'000;
    data.manifest.workload = {{"scene", "cornell/hash"}, {"camera", "camera/exact"}, {"settings", "settings/exact"},
                              {"extent", "1280x720"},    {"cache_state", "warm"},    {"phase", "steady"}};
    data.manifest.metadata = {{"device", "fake-unit-test-device"}, {"driver", "test-driver"}, {"build_configuration", "test"}};
    data.manifest.metadata["executable_sha256"] = std::string(64, 'a');
    data.manifest.metadata["shader_sha256"] = std::string(64, 'b');
    data.manifest.metadata["project_sha256"] = std::string(64, 'c');
    Event event;
    event.id = 901;
    event.sequence = 1;
    event.begin = 200;
    event.end = 300;
    event.thread = 22;
    event.clock_domain = 7;
    event.kind = EventKind::CpuSpan;
    event.category = Category::Asset;
    std::copy_n("asset work", 10, event.label.begin());
    data.events.push_back(event);
    for (unsigned index = 0; index != 100; ++index) {
        FrameSummary frame;
        frame.id = 1000 + index;
        frame.sequence = index + 1;
        frame.kind = FrameKind::Scene;
        frame.renderer_id = 88;
        frame.scene_image_id = 500 + index;
        frame.settings_revision = 99;
        frame.sample_begin = index;
        frame.sample_end = index + 1;
        frame.begin = 100 + index * 10;
        frame.end = frame.begin + 10;
        frame.cpu_elapsed_ms = 1.0;
        frame.gpu_elapsed_ms = 10.0 + index;
        frame.gpu_status = Status::Valid;
        frame.width = 1280;
        frame.height = 720;
        std::copy_n("Cornell", 7, frame.label.begin());
        data.frames.push_back(frame);
    }
    return data;
}

void export_and_validation(std::filesystem::path const& directory) {
    auto data = fixture();
    for (auto& frame : data.frames)
        frame.render_settings_identity = 777;
    auto const exported = directory / "complete";
    export_session(data, exported);
    auto loaded = read_session(exported);
    require(loaded.frames.size() == 100 && loaded.frames[9].scene_image_id == 509 && loaded.events[0].category == Category::Asset &&
                loaded.manifest.workload == data.manifest.workload && loaded.clock_domain == 7 &&
                loaded.frames[9].settings_revision == 99 && loaded.frames[9].render_settings_identity == 777,
            "Native session round-trip must preserve identity, raw clock, validity, revision and workload metadata.");
    require(std::filesystem::file_size(exported / "timeline.pftrace") > 0 && !std::filesystem::exists(exported / "incomplete.json"),
            "Complete sessions expose Perfetto and clear the incomplete marker.");
    require(read_text(exported / "events.csv").find("cpu_span,asset,valid,0.1") != std::string::npos,
            "CPU CSV units must use the recorded clock frequency.");
    rejects([&] { export_session(data, exported); }, "Existing session artifacts must never be overwritten.");
    rejects([&] { read_session(exported, 32); }, "Reader must enforce input byte bounds before allocation.");
    auto       original = Json::parse(read_text(exported / "session.json"));
    auto const invalid = directory / "invalid.json";
    auto       document = original;
    for (auto& frame : document["frames"])
        frame.erase("render_settings_identity");
    auto const legacy = directory / "legacy-settings.json";
    write_text(legacy, document.dump());
    auto const legacy_loaded = read_session(legacy);
    require(legacy_loaded.frames[9].render_settings_identity == 0 && legacy_loaded.frames[9].settings_revision == 99,
            "Legacy v1 frames retain their original settings identity without inventing a host revision.");
    require(!compare_sessions(legacy_loaded, loaded).comparable,
            "Legacy and explicit settings identities must not silently compare across different semantics.");
    document = original;
    document["frames"][0]["render_settings_identity"] = 0U;
    write_text(invalid, document.dump());
    rejects([&] { read_session(invalid); }, "An explicitly present render settings identity cannot be zero.");
    document = original;
    document["frames"][0]["render_settings_identity"] = -1;
    write_text(invalid, document.dump());
    rejects([&] { read_session(invalid); }, "Render settings identity must be an unsigned integer.");
    document = original;
    document["frames"][0]["extra"] = 1U;
    write_text(invalid, document.dump());
    rejects([&] { read_session(invalid); }, "Optional identity support must not relax unrelated frame fields.");
    document = original;
    document["version"] = 999U;
    write_text(invalid, document.dump());
    rejects([&] { read_session(invalid); }, "Future schema versions must be rejected.");
    document = original;
    document["extra"] = 1;
    write_text(invalid, document.dump());
    rejects([&] { read_session(invalid); }, "Unknown fields must be rejected.");
    document = original;
    document["frames"][0]["gpu_status"] = 255U;
    write_text(invalid, document.dump());
    rejects([&] { read_session(invalid); }, "Unknown validity states must be rejected.");
    document = original;
    document["events"][0]["end"] = 0U;
    write_text(invalid, document.dump());
    rejects([&] { read_session(invalid); }, "Negative intervals must be rejected.");
    document = original;
    document["complete"] = false;
    write_text(invalid, document.dump());
    rejects([&] { read_session(invalid); }, "Incomplete capture must not pass as a complete session.");
    auto incomplete = read_session(invalid, 128ULL * 1024 * 1024, true);
    require(!incomplete.complete && !compare_sessions(incomplete, loaded).comparable,
            "Explicit incomplete inspection preserves incomplete state and cannot enable comparison.");
    std::string duplicate = original.dump();
    duplicate.insert(1, "\"version\":1,");
    write_text(invalid, duplicate);
    rejects([&] { read_session(invalid); }, "Duplicate JSON fields must be rejected rather than overwritten.");
    write_text(invalid, original.dump().substr(0, 100));
    rejects([&] { read_session(invalid); }, "Truncated JSON must be rejected.");
    write_text(exported / "incomplete.json", "{}");
    rejects([&] { read_session(exported); }, "An incomplete export marker must gate catalog consumption.");
    require(!read_session(exported, 128ULL * 1024 * 1024, true).complete,
            "Explicit inspection of an interrupted export must never promote its complete flag.");
    std::filesystem::remove(exported / "incomplete.json");
    data.complete = false;
    auto const incomplete_directory = directory / "explicit-incomplete";
    export_session(data, incomplete_directory);
    require(std::filesystem::exists(incomplete_directory / "incomplete.json") &&
                !read_session(incomplete_directory, 128ULL * 1024 * 1024, true).complete,
            "An incomplete native capture retains its catalog marker even when every artifact file was written.");
    data = fixture();
    data.trigger = data.begin - 1;
    rejects([&] { export_session(data, directory / "bad-trigger"); }, "Export rejects trigger bounds that its reader cannot accept.");
    require(!std::filesystem::exists(directory / "bad-trigger"), "Invalid header must be rejected before creating output.");
    data = fixture();
    data.detailed_pre_trigger = true;
    rejects([&] { export_session(data, directory / "bad-coverage"); }, "Native export cannot claim detailed pretrigger coverage.");
    data = fixture();
    data.events.front().label.fill('x');
    require(session_json::encode(data.events.front()).at("label").get<std::string>().size() == data.events.front().label.size(),
            "Encoding a nonterminated fixed buffer is bounded to that buffer.");
    rejects([&] { export_session(data, directory / "nonterminated"); },
            "Nonterminated public records cannot produce unreadable complete sessions.");
    require(std::filesystem::exists(directory / "nonterminated" / "incomplete.json"),
            "Invalid record export retains an incomplete marker.");
    data = fixture();
    data.events.clear();
    data.frames.clear();
    for (unsigned index = 0; index != 300; ++index) {
        data.manifest.metadata["large-" + std::to_string(index)] = std::string(16384, 'x');
    }
    rejects([&] { export_session(data, directory / "large-header"); },
            "Aggregate metadata must be bounded even with no event/frame records.");
    require(!std::filesystem::exists(directory / "large-header"), "Oversized metadata is rejected before output is created.");
}

void settings_identity_comparisons() {
    auto before = fixture();
    before.settings.sparse_events = false;
    before.events.clear();
    for (auto& frame : before.frames)
        frame.render_settings_identity = 777;
    auto after = before;
    for (auto& frame : after.frames)
        frame.settings_revision = 199;
    require(compare_sessions(before, after).comparable,
            "Local revision counters can differ between sessions with identical exact settings and no sparse events.");
    after.frames.back().render_settings_identity = 778;
    require(!compare_sessions(before, after).comparable,
            "Effective render changes cannot hide behind an unchanged host revision or disabled sparse events.");
    after = before;
    after.frames.back().settings_revision = 100;
    require(!compare_sessions(before, after).comparable,
            "A host revision change remains explicit even when the effective settings hash is unchanged.");
    after = before;
    for (auto& frame : after.frames)
        frame.settings_revision = 0;
    require(compare_sessions(before, after).comparable,
            "Direct-render callers may omit a local revision when they retain a stable effective settings identity.");
    after.frames.back().render_settings_identity = 778;
    require(!compare_sessions(before, after).comparable,
            "Direct-render captures without host revisions still reject mixed effective settings.");
    after = before;
    after.frames.back().render_settings_identity = 0;
    require(!compare_sessions(before, after).comparable, "A session cannot mix legacy and explicit settings identity semantics.");
}

void comparisons() {
    settings_identity_comparisons();
    auto before = fixture();
    auto after = before;
    for (auto& frame : after.frames) {
        frame.gpu_elapsed_ms *= 2;
    }
    auto result = compare_sessions(before, after);
    require(result.comparable, "Matching exact workloads and environments should be comparable.");
    auto metric = std::find_if(result.metrics.begin(), result.metrics.end(),
                               [](auto const& value) { return value.metric.ends_with(":gpu_elapsed_ms"); });
    require(metric != result.metrics.end() && metric->before.count == 100 && metric->before.p99 == 108 &&
                metric->median_delta_percent == 100.0,
            "Quantiles and percentage deltas must be defined and reproducible.");
    auto focused = before;
    focused.manifest.metadata["profile_view"] = "12";
    focused.manifest.metadata["profile_host"] = "0";
    for (auto& frame : focused.frames)
        frame.view_id = 12;
    auto unrelated = focused.frames.back();
    unrelated.view_id = 0;
    unrelated.gpu_elapsed_ms = 900;
    focused.frames.push_back(unrelated);
    auto filtered = compare_sessions(focused, focused);
    require(std::ranges::any_of(filtered.metrics,
                                [](auto const& metric) {
                                    return metric.metric.ends_with(":gpu_elapsed_ms") && metric.before.count == 100 &&
                                           metric.before.maximum < 900;
                                }),
            "Thumbnail contaminated selected viewport timing");
    after.manifest.workload["settings"] = "different settings";
    require(!compare_sessions(before, after).comparable, "Different rendering work must not produce a regression verdict.");
    after = before;
    after.manifest.workload.erase("camera");
    require(!compare_sessions(before, after).comparable, "Missing camera provenance is not an exact match.");
    after = before;
    after.truncated = true;
    require(!compare_sessions(before, after).comparable, "Truncated captures cannot be accepted as complete regression samples.");
    after = before;
    after.statistics_end.event_queue_overflows = 1;
    require(!compare_sessions(before, after).comparable,
            "Queue-overflow counters qualify comparison even if an incorrectly produced completeness flag is still true.");
    after = before;
    after.manifest.metadata["project_sha256"] = std::string(64, 'd');
    require(!compare_sessions(before, after).comparable, "Same path with changed scene/material content is not the same workload.");
    after = before;
    after.manifest.metadata["shader_sha256"] = std::string(64, 'd');
    result = compare_sessions(before, after);
    require(result.comparable && result.identity_changes.size() == 1,
            "Code/shader changes remain comparable with explicit artifact identities.");
    after = before;
    after.frames.back().settings_revision += 1;
    require(!compare_sessions(before, after).comparable, "Mixed render settings cannot hide behind the initial manifest.");
    after = before;
    after.frames[0].camera_revision = 1;
    after.frames[1].camera_revision = 2;
    require(!compare_sessions(before, after).comparable, "Camera motion inside a capture must qualify the comparison.");
    after = before;
    after.frames.back().width += 1;
    require(!compare_sessions(before, after).comparable, "Changing render resolution cannot be aggregated as an exact workload.");
    after = before;
    after.frames.back().sample_begin = 0;
    after.frames.back().sample_end = 1;
    require(!compare_sessions(before, after).comparable, "Accumulation resets differ from ordinary progressive sample advancement.");
    after = before;
    after.frames.back().renderer_id = 12345;
    require(!compare_sessions(before, after).comparable, "Unmapped multiple scene renderers are not one comparable population.");
    after = before;
    after.frames.back().status = Status::Error;
    require(!compare_sessions(before, after).comparable, "A valid GPU interval from failed output cannot pass a regression comparison.");
    after = before;
    after.frames.back().gpu_status = Status::Error;
    require(!compare_sessions(before, after).comparable, "A valid CPU record cannot conceal failed GPU work in a regression comparison.");
    after = before;
    after.events.front().status = Status::Error;
    require(!compare_sessions(before, after).comparable, "Explicit error diagnostics invalidate successful-workload comparison.");
    after = before;
    auto changed_policy = make_event(EventKind::Instant, Category::Capture, "Diagnostics settings changed");
    changed_policy.sequence = 1;
    changed_policy.begin = changed_policy.end = 200;
    after.events.front() = changed_policy;
    require(!compare_sessions(before, after).comparable, "GPU/vendor instrumentation changes cannot hide behind unchanged core settings.");
    after = before;
    before.manifest.instrumentation["tracy_connection_changed"] = "true";
    after.manifest.instrumentation["tracy_connection_changed"] = "true";
    require(!compare_sessions(before, after).comparable,
            "Identically flagged captures still cannot compare across a Tracy connection discontinuity.");
    before.manifest.instrumentation.erase("tracy_connection_changed");
    after = before;
    for (auto& frame : after.frames) {
        frame.gpu_status = Status::Unsupported;
    }
    result = compare_sessions(before, after);
    metric = std::find_if(result.metrics.begin(), result.metrics.end(),
                          [](auto const& value) { return value.metric.ends_with(":gpu_elapsed_ms"); });
    require(!result.comparable && metric->after.count == 0, "Unsupported GPU metrics are missing samples, never valid zero timings.");
    auto quantile = distribution({1, 2, 3, 4});
    require(quantile.median == 2 && quantile.p99 == 4 && !quantile.tails_sufficient,
            "Small-series quantile convention and sample warning must be explicit.");
    rejects([] { distribution({std::numeric_limits<double>::infinity()}); }, "Nonfinite samples must not enter timing statistics.");
}

void asynchronous_session(std::filesystem::path const& directory) {
    Recorder        source;
    SessionRecorder session(source);
    source.publish(make_event(EventKind::Lifecycle, Category::Startup, "before trigger"));
    SessionRequest request;
    request.directory = directory / "trigger";
    request.pre_trigger_ms = 1000;
    request.post_trigger_ms = 100;
    request.enrich_manifest = [](CaptureManifest& manifest) { manifest.metadata["worker_enriched"] = "yes"; };
    request.finalize_manifest = [](CaptureManifest& manifest, CaptureWindow const& window) {
        require(window.begin <= window.end, "Finalizer receives actual capture bounds.");
        manifest.metadata["finalized_frames"] = std::to_string(window.frames.size());
    };
    std::string error;
    require(session.trigger(request, &error), "Trigger session should start asynchronously.");
    require(!session.start(request, &error), "Overlapping sessions must be rejected.");
    source.publish(make_event(EventKind::Instant, Category::Editor, "after trigger"));
    FrameSummary completed;
    completed.begin = completed.end = now();
    source.publish(completed);
    test_clock.fetch_add(200000); // deterministic deadline advance; no GPU or benchmark
    session.wait();
    auto progress = session.progress();
    require(progress.state == SessionState::Complete && !progress.detailed_pre_trigger,
            "Async session must finish with truthful coarse coverage.");
    auto result = read_session(request.directory);
    require(result.coarse_pre_trigger && result.events.size() >= 2 && result.manifest.metadata.at("worker_enriched") == "yes" &&
                result.manifest.metadata.at("finalized_frames") == "1",
            "Trigger capture retains actual pre/post events and enriches metadata off the producer thread.");
    request.directory = directory / "manual";
    request.include_pre_trigger = false;
    request.duration_ms = 0;
    require(session.start(request, &error), "A completed exporter can be reused for a new session.");
    source.publish(make_event(EventKind::Instant, Category::Editor, "manual"));
    session.stop();
    session.wait();
    require(session.progress().state == SessionState::Complete, "Manual stop must drain and export without another rendered frame.");
    source.clear();
    request.directory = directory / "after-clear";
    request.enrich_manifest = [&source](CaptureManifest&) {
        source.publish(make_event(EventKind::Instant, Category::Capture, "after history clear"));
    };
    require(session.start(request, &error), "Session can start after history was cleared.");
    session.stop();
    session.wait();
    result = read_session(request.directory);
    require(result.dropped_events == 0 && result.dropped_frames == 0 && !result.truncated,
            "A cleared ring's retained publication counters must not become invented capture losses.");
    request.enrich_manifest = {};
    Settings bounded = source.settings();
    bounded.capture_event_limit = 16;
    source.configure(bounded);
    request.directory = directory / "bounded";
    require(session.start(request, &error), "Bounded session starts.");
    for (unsigned index = 0; index != 100; ++index) {
        source.publish(make_event(EventKind::Instant, Category::General, "bounded"));
    }
    session.stop();
    session.wait();
    result = read_session(request.directory);
    require(result.events.size() <= 16 && result.truncated && result.dropped_events > 0,
            "Exporter pressure must be bounded and counted, never stall the producer or silently discard data.");
}
} // namespace

TEST(DiagnosticsCore, RecorderStorage) {
    Settings settings;
    settings.event_capacity = 32;
    settings.frame_capacity = 32;
    Recorder       source(settings);
    auto const     initial = source.storage();
    constexpr auto staging_payload_bytes =
        Recorder::event_staging_capacity * sizeof(Event) + Recorder::frame_staging_capacity * sizeof(FrameSummary);
    require(initial.implementation_bytes >= staging_payload_bytes &&
                initial.history_live_bytes == 32 * (sizeof(Event) + sizeof(FrameSummary)) &&
                initial.history_peak_bytes == initial.history_live_bytes && initial.history_allocations == 2,
            "The recorder must account for its initial requested storage.");
    source.publish(make_event(EventKind::Instant, Category::General, "storage"));
    static_cast<void>(source.snapshot());
    auto const after_publish = source.storage();
    require(after_publish.history_live_bytes == initial.history_live_bytes && after_publish.history_allocations == 2,
            "Publishing and reading history must not allocate within the tracked buffers.");
    settings.event_capacity = 64;
    source.configure(settings);
    auto const configured = source.storage();
    require(configured.implementation_bytes == initial.implementation_bytes &&
                configured.history_live_bytes == 64 * sizeof(Event) + 32 * sizeof(FrameSummary) &&
                configured.history_peak_bytes == initial.history_live_bytes + configured.history_live_bytes &&
                configured.history_allocations == 4,
            "The high-water mark must account for old and new buffers during a resize.");
}

TEST(DiagnosticsCore, Contracts) {
    if (tajs::test::execute_in_fresh_process())
        return;
    tajs::test::TestDirectory temp;
    require(install_clock({clock_read, 1'000'000, 7, "test"}), "A provider can be installed before first use.");
    std::filesystem::path const root(temp.path());
    std::filesystem::create_directories(root);
    std::filesystem::path directory;
    auto const            stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    for (unsigned attempt = 0; attempt != 1024; ++attempt) {
        auto candidate = root / ("run-" + std::to_string(stamp) + "-" + std::to_string(attempt));
        if (std::filesystem::create_directory(candidate)) {
            directory = std::move(candidate);
            break;
        }
    }
    require(!directory.empty(), "Could not allocate an isolated diagnostics test directory.");
    recorder_contract();
    concurrent_producers();
    staging_overflow_and_reuse();
    concurrent_collection_cycles();
    pending_publication_boundary();
    background_history();
    export_and_validation(directory);
    comparisons();
    asynchronous_session(directory);
    require(!install_clock({clock_read, 1000, 9, "late"}), "Clock domain cannot change after recording begins.");
    std::cout << "Diagnostics core: bounded concurrency, lifecycle, async export, strict sessions, validity and comparisons passed.\n";
    std::cout << "Artifacts: " << directory.generic_string() << '\n';
}
