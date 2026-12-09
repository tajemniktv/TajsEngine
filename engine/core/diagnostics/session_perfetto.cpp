#include "engine/core/diagnostics/session.h"

#include <algorithm>
#include <bit>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <tuple>

namespace tajs::diagnostics {
namespace {
// Small, non-interned TrackEvent protobuf writer. Field numbers/types are from
// google/perfetto's public trace_packet, track_event, track_descriptor,
// debug_annotation and clock_snapshot schemas (Apache-2.0). No Perfetto source
// code is copied and no tracing SDK/service is injected into the engine.
using Bytes = std::string;
void varint(Bytes& bytes, std::uint64_t value) {
    while (value >= 128) {
        bytes.push_back(static_cast<char>((value & 127) | 128));
        value >>= 7;
    }
    bytes.push_back(static_cast<char>(value));
}
void integer(Bytes& bytes, std::uint32_t field, std::uint64_t value) {
    varint(bytes, static_cast<std::uint64_t>(field) << 3);
    varint(bytes, value);
}
void message(Bytes& bytes, std::uint32_t field, std::string_view value) {
    varint(bytes, (static_cast<std::uint64_t>(field) << 3) | 2);
    varint(bytes, value.size());
    bytes.append(value);
}
void fixed(Bytes& bytes, std::uint32_t field, std::uint64_t value) {
    varint(bytes, (static_cast<std::uint64_t>(field) << 3) | 1);
    for (unsigned index = 0; index != 8; ++index) {
        bytes.push_back(static_cast<char>((value >> (index * 8)) & 255));
    }
}
void annotation(Bytes& event, std::string_view name, std::string_view value) {
    Bytes data;
    message(data, 10, name);
    message(data, 6, value);
    message(event, 4, data);
}
void annotation(Bytes& event, std::string_view name, std::uint64_t value) {
    Bytes data;
    message(data, 10, name);
    integer(data, 3, value);
    message(event, 4, data);
}
void annotation(Bytes& event, std::string_view name, double value) {
    Bytes data;
    message(data, 10, name);
    fixed(data, 5, std::bit_cast<std::uint64_t>(value));
    message(event, 4, data);
}
void packet(std::ofstream& file, Bytes const& value) {
    Bytes header;
    varint(header, 10);
    varint(header, value.size());
    file.write(header.data(), static_cast<std::streamsize>(header.size()));
    file.write(value.data(), static_cast<std::streamsize>(value.size()));
    if (file.tellp() > 128LL * 1024 * 1024) {
        throw std::runtime_error("Perfetto export exceeded its 128 MiB bound.");
    }
}
void descriptor(std::ofstream& file, std::uint64_t uuid, std::string_view name, bool counter = false, std::string_view unit = {}) {
    Bytes data;
    integer(data, 1, uuid);
    message(data, 2, name);
    if (uuid != 1) {
        integer(data, 5, 1);
    }
    integer(data, 9, 1); // Never merge synthetic tracks with OS thread tracks.
    if (counter) {
        Bytes detail;
        message(detail, 6, unit);
        message(data, 8, detail);
    }
    Bytes envelope;
    integer(envelope, 10, 1);
    message(envelope, 60, data);
    packet(file, envelope);
}
std::uint64_t normalized_time(SessionData const& session, Tick tick) {
    Tick const elapsed = tick > session.begin ? tick - session.begin : 0;
    auto const nanoseconds = static_cast<long double>(elapsed) * 1'000'000'000.0L / static_cast<long double>(session.clock_frequency);
    if (nanoseconds > static_cast<long double>(std::numeric_limits<std::uint64_t>::max())) {
        throw std::invalid_argument("Perfetto session-relative time overflow.");
    }
    return static_cast<std::uint64_t>(nanoseconds);
}
void event_packet(std::ofstream& file, std::uint64_t timestamp, Bytes const& event) {
    Bytes envelope;
    integer(envelope, 10, 1);
    integer(envelope, 8, timestamp);
    integer(envelope, 58, 64);
    message(envelope, 11, event);
    packet(file, envelope);
}
struct Point {
    Tick          tick;
    std::uint32_t type;
    std::uint64_t track;
    std::size_t   source;
    bool          frame = false;
};
} // namespace

void export_perfetto(SessionData const& session, std::filesystem::path const& path) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.exceptions(std::ios::badbit | std::ios::failbit);
    // The exported trace has a deliberately synthetic zero origin. The clock
    // snapshot connects only this file's synthetic clocks, not QPC to BOOTTIME.
    // Raw source domain/ticks/frequency are retained as annotations and JSON.
    Bytes clock;
    integer(clock, 1, 64);
    integer(clock, 2, 0);
    Bytes synthetic;
    integer(synthetic, 1, 6);
    integer(synthetic, 2, 0);
    Bytes snapshot;
    message(snapshot, 1, clock);
    message(snapshot, 1, synthetic);
    Bytes initial;
    integer(initial, 10, 1);
    integer(initial, 13, 1);
    message(initial, 6, snapshot);
    packet(file, initial);
    descriptor(file, 1, "TajsEngine native diagnostics (coarse, session-relative)");
    descriptor(file, 2, "Frame summaries (distinct scene, editor, present and display signals)");
    Bytes contract;
    integer(contract, 9, 3);
    integer(contract, 11, 1);
    message(contract, 23, "Trace clock and coverage");
    annotation(contract, "clock_contract",
               "Synthetic session-relative nanoseconds; do not merge with OS/Tracy clocks without measured anchors");
    annotation(contract, "source_clock", session.clock_name);
    annotation(contract, "source_frequency", session.clock_frequency);
    annotation(contract, "source_begin", session.begin);
    annotation(contract, "source_domain", static_cast<std::uint64_t>(session.clock_domain));
    annotation(contract, "coverage", "Bounded coarse native records; not a full Tracy conversion");
    event_packet(file, 0, contract);

    std::map<std::uint64_t, std::uint64_t>                            thread_tracks;
    std::map<std::tuple<std::string, std::string, Id>, std::uint64_t> counter_tracks;
    std::uint64_t                                                     next_track = 3;
    std::vector<Point>                                                points;
    points.reserve(session.events.size() * 2 + session.frames.size());
    for (std::size_t index = 0; index < session.events.size(); ++index) {
        auto const& event = session.events[index];
        if (event.end < session.begin || event.begin > session.end) {
            continue;
        }
        auto [thread, inserted] = thread_tracks.try_emplace(event.thread, next_track);
        if (inserted) {
            descriptor(file, next_track, "Process-local thread " + std::to_string(event.thread));
            ++next_track;
        }
        auto track = thread->second;
        if ((event.kind == EventKind::Counter || event.kind == EventKind::Telemetry) && event.status == Status::Valid) {
            auto const key = std::make_tuple(std::string(text_view(event.label)), std::string(text_view(event.unit)), event.related_id);
            auto [counter, new_counter] = counter_tracks.try_emplace(key, next_track);
            if (new_counter) {
                descriptor(file, next_track, std::get<0>(key) + " [" + std::to_string(event.related_id) + "]", true, text_view(event.unit));
                ++next_track;
            }
            points.push_back({std::max(event.begin, session.begin), 4, counter->second, index});
        } else if ((event.kind == EventKind::CpuSpan || event.kind == EventKind::CpuWait) && event.status == Status::Valid &&
                   event.end > event.begin) {
            points.push_back({std::max(event.begin, session.begin), 1, track, index});
            points.push_back({std::min(event.end, session.end), 2, track, index});
        } else {
            points.push_back({std::max(event.begin, session.begin), 3, track, index});
        }
    }
    for (std::size_t index = 0; index < session.frames.size(); ++index) {
        auto const& frame = session.frames[index];
        if (frame.end >= session.begin && frame.end <= session.end) {
            points.push_back({frame.end, 3, 2, index, true});
        }
    }
    std::stable_sort(points.begin(), points.end(), [&session](Point const& left, Point const& right) {
        if (left.tick != right.tick) {
            return left.tick < right.tick;
        }
        if (!left.frame && !right.frame && left.track == right.track && left.type == right.type) {
            auto const& a = session.events[left.source];
            auto const& b = session.events[right.source];
            if (left.type == 1 && a.end != b.end) {
                return a.end > b.end;
            }
            if (left.type == 2 && a.begin != b.begin) {
                return a.begin > b.begin;
            }
        }
        // Close prior spans before opening adjacent ones at the same timestamp.
        auto order = [](std::uint32_t type) { return type == 2 ? 0 : (type == 1 ? 1 : 2); };
        return order(left.type) < order(right.type);
    });
    for (auto const& point : points) {
        Bytes event;
        integer(event, 9, point.type);
        integer(event, 11, point.track);
        if (point.frame) {
            auto const& frame = session.frames[point.source];
            message(event, 23, text_view(frame.label));
            annotation(event, "frame_id", frame.id);
            annotation(event, "kind", static_cast<std::uint64_t>(frame.kind));
            annotation(event, "status", status_name(frame.status));
            annotation(event, "gpu_status", status_name(frame.gpu_status));
            annotation(event, "scene_image_id", frame.scene_image_id);
            annotation(event, "source_frame_id", frame.source_frame_id);
            annotation(event, "view_id", frame.view_id);
            annotation(event, "host_id", frame.host_id);
            annotation(event, "renderer_id", frame.renderer_id);
            annotation(event, "reused_image", static_cast<std::uint64_t>(frame.reused_image));
            annotation(event, "generated", static_cast<std::uint64_t>(frame.generated));
            if (frame.status == Status::Valid) {
                annotation(event, "cpu_elapsed_ms", frame.cpu_elapsed_ms);
            }
            if (frame.gpu_status == Status::Valid) {
                annotation(event, "gpu_elapsed_ms", frame.gpu_elapsed_ms);
            }
        } else if (point.type != 2) {
            auto const& source = session.events[point.source];
            message(event, 23, text_view(source.label));
            message(event, 22, category_name(source.category));
            annotation(event, "id", source.id);
            annotation(event, "parent_id", source.parent_id);
            annotation(event, "related_id", source.related_id);
            annotation(event, "status", status_name(source.status));
            annotation(event, "kind", event_kind_name(source.kind));
            annotation(event, "raw_begin", source.begin);
            annotation(event, "raw_end", source.end);
            annotation(event, "detail", text_view(source.detail));
            annotation(event, "boundary_truncated", static_cast<std::uint64_t>(source.boundary_truncated));
            if (point.type == 4) {
                fixed(event, 44, std::bit_cast<std::uint64_t>(source.value));
            } else if (source.status == Status::Valid) {
                annotation(event, "value", source.value);
            }
            if (source.kind == EventKind::AsyncBegin) {
                fixed(event, 47, source.related_id ? source.related_id : source.id);
            }
            if (source.kind == EventKind::AsyncEnd) {
                fixed(event, 48, source.related_id ? source.related_id : source.id);
            }
        }
        event_packet(file, normalized_time(session, point.tick), event);
    }
    file.flush();
}
} // namespace tajs::diagnostics
