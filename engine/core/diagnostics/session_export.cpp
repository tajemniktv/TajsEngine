#include "engine/core/diagnostics/session_json.h"

#include <fstream>
#include <iomanip>
#include <set>
#include <sstream>

namespace tajs::diagnostics {
void export_perfetto(SessionData const& session, std::filesystem::path const& path);
namespace {
using namespace session_json;
constexpr std::uint64_t export_byte_limit = 128ULL * 1024 * 1024;

std::ofstream output(std::filesystem::path const& path) {
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream.exceptions(std::ios::badbit | std::ios::failbit);
    return stream;
}
void check_size(std::ofstream& stream) {
    if (stream.tellp() > static_cast<std::streamoff>(export_byte_limit)) {
        throw std::runtime_error("Session export exceeded the 128 MiB per-file bound; partial data retained for recovery.");
    }
}
std::string csv(std::string_view text) {
    std::string result = "\"";
    // CSV values can be opened in spreadsheets without executing formulas.
    if (!text.empty() && (text.front() == '=' || text.front() == '+' || text.front() == '-' || text.front() == '@')) {
        result += '\'';
    }
    for (char value : text) {
        if (value == '\"') {
            result += '\"';
        }
        result += value;
    }
    result += '\"';
    return result;
}
std::string_view frame_name(FrameKind kind) {
    constexpr std::array names{"editor", "scene", "composition", "present", "display"};
    return names.at(static_cast<std::size_t>(kind));
}
void write_events(SessionData const& session, std::filesystem::path const& path) {
    auto file = output(path);
    file
        << "sequence,id,parent_id,related_id,frame_id,thread,clock_domain,begin_ticks,end_ticks,kind,category,status,elapsed_ms,value,unit,label,detail,text_truncated,boundary_truncated,payload0,payload1,payload2,payload3\n";
    file << std::setprecision(17);
    for (auto const& event : session.events) {
        file << event.sequence << ',' << event.id << ',' << event.parent_id << ',' << event.related_id << ',' << event.frame_id << ','
             << event.thread << ',' << event.clock_domain << ',' << event.begin << ',' << event.end << ',' << event_kind_name(event.kind)
             << ',' << category_name(event.category) << ',' << status_name(event.status) << ',';
        // GPU and presentation events are observations on CPU time, not CPU scopes.
        if ((event.kind == EventKind::CpuSpan || event.kind == EventKind::CpuWait) && event.status == Status::Valid &&
            !event.boundary_truncated) {
            file << static_cast<double>(event.end - event.begin) * 1000.0 / static_cast<double>(session.clock_frequency);
        }
        file << ',';
        if (event.status == Status::Valid || event.status == Status::Cached) {
            file << event.value;
        }
        file << ',' << csv(text_view(event.unit)) << ',' << csv(text_view(event.label)) << ',' << csv(text_view(event.detail)) << ','
             << event.text_truncated << ',' << event.boundary_truncated;
        for (auto value : event.payload) {
            file << ',' << value;
        }
        file << '\n';
        check_size(file);
    }
}
void write_frames(SessionData const& session, std::filesystem::path const& path) {
    auto file = output(path);
    file
        << "sequence,id,kind,view_id,host_id,update_id,project_generation,renderer_id,recording_id,submission_id,fence_value,scene_image_id,source_frame_id,settings_revision,render_settings_identity,scene_revision,camera_revision,begin_ticks,end_ticks,status,gpu_status,cpu_elapsed_ms,gpu_elapsed_ms,reused_image,generated,width,height,sample_begin,sample_end,label\n";
    file << std::setprecision(17);
    for (auto const& frame : session.frames) {
        file << frame.sequence << ',' << frame.id << ',' << frame_name(frame.kind) << ',' << frame.view_id << ',' << frame.host_id << ','
             << frame.update_id << ',' << frame.project_generation << ',' << frame.renderer_id << ',' << frame.recording_id << ','
             << frame.submission_id << ',' << frame.fence_value << ',' << frame.scene_image_id << ',' << frame.source_frame_id << ','
             << frame.settings_revision << ',' << frame.render_settings_identity << ',' << frame.scene_revision << ','
             << frame.camera_revision << ',' << frame.begin << ',' << frame.end << ',' << status_name(frame.status) << ','
             << status_name(frame.gpu_status) << ',';
        if (frame.status == Status::Valid) {
            file << frame.cpu_elapsed_ms;
        }
        file << ',';
        if (frame.gpu_status == Status::Valid) {
            file << frame.gpu_elapsed_ms;
        }
        file << ',' << frame.reused_image << ',' << frame.generated << ',' << frame.width << ',' << frame.height << ','
             << frame.sample_begin << ',' << frame.sample_end << ',' << csv(text_view(frame.label)) << '\n';
        check_size(file);
    }
}
Json session_header(SessionData const& session) {
    return {{"format", "tajs.diagnostics.session"},
            {"version", session.version},
            {"id", session.id},
            {"manifest", encode(session.manifest)},
            {"settings", encode(session.settings)},
            {"clock_name", session.clock_name},
            {"clock_domain", session.clock_domain},
            {"clock_frequency", session.clock_frequency},
            {"begin", session.begin},
            {"trigger", session.trigger},
            {"end", session.end},
            {"complete", session.complete},
            {"truncated", session.truncated},
            {"coarse_pre_trigger", session.coarse_pre_trigger},
            {"detailed_pre_trigger", session.detailed_pre_trigger},
            {"dropped_events", session.dropped_events},
            {"dropped_frames", session.dropped_frames},
            {"statistics_begin", encode(session.statistics_begin)},
            {"statistics_end", encode(session.statistics_end)}};
}
void write_native(SessionData const& session, std::filesystem::path const& path) {
    auto file = output(path);
    auto header = session_header(session).dump();
    header.pop_back();
    file << header << ",\"events\":[";
    check_size(file);
    bool          first = true;
    std::uint64_t previous = 0;
    for (auto const& event : session.events) {
        if (!first) {
            file << ',';
        }
        first = false;
        auto       encoded = encode(event);
        auto const validated = decode_event(encoded);
        if (validated.sequence <= previous || validated.clock_domain != session.clock_domain) {
            throw std::invalid_argument("Unordered event sequence or foreign CPU clock domain in export.");
        }
        previous = validated.sequence;
        file << encoded.dump();
        check_size(file);
    }
    file << "],\"frames\":[";
    first = true;
    previous = 0;
    for (auto const& frame : session.frames) {
        if (!first) {
            file << ',';
        }
        first = false;
        auto       encoded = encode(frame);
        auto const validated = decode_frame(encoded);
        if (validated.sequence <= previous) {
            throw std::invalid_argument("Unordered frame sequence in export.");
        }
        previous = validated.sequence;
        file << encoded.dump();
        check_size(file);
    }
    file << "]}\n";
    check_size(file);
    file.flush();
}
} // namespace

void export_session(SessionData const& session, std::filesystem::path const& directory) {
    validate_settings(session.settings);
    if (session.version != session_schema_version || session.id == 0 || session.clock_frequency == 0 || session.clock_domain == 0 ||
        session.end < session.begin || session.trigger < session.begin || session.trigger > session.end || session.detailed_pre_trigger ||
        session.events.size() > session.settings.capture_event_limit || session.frames.size() > session.settings.capture_frame_limit) {
        throw std::invalid_argument("Invalid session for export.");
    }
    // Validate public metadata before making output visible.
    static_cast<void>(decode_manifest(encode(session.manifest)));
    static_cast<void>(string(Json(session.clock_name)));
    if (directory.empty()) {
        throw std::invalid_argument("Missing session export directory.");
    }
    if (!directory.parent_path().empty()) {
        std::filesystem::create_directories(directory.parent_path());
    }
    if (!std::filesystem::create_directory(directory)) {
        throw std::invalid_argument("Session export directory already exists.");
    }
    try {
        {
            auto marker = output(directory / "incomplete.json");
            marker << "{\"format\":\"tajs.diagnostics.partial\",\"complete\":false}\n";
        }
        write_native(session, directory / "session.json.part");
        write_frames(session, directory / "frames.csv.part");
        write_events(session, directory / "events.csv.part");
        export_perfetto(session, directory / "timeline.pftrace.part");
        {
            auto summary = output(directory / "README.txt.part");
            summary
                << "TajsEngine diagnostics session " << session.id << "\n"
                << "Schema: " << session.version << "; clock: " << session.clock_name << " @ " << session.clock_frequency << " ticks/s\n"
                << "Native coarse events: " << session.events.size() << "; frame summaries: " << session.frames.size() << '\n'
                << "Truncated: " << session.truncated << "; dropped events: " << session.dropped_events
                << "; dropped frames: " << session.dropped_frames << '\n'
                << "CPU spans include descheduling and waits. GPU elapsed, present calls and display observations remain distinct.\n"
                << "timeline.pftrace is a sparse native timeline with a session-relative clock, not a Tracy conversion or an OS trace.\n"
                << "Do not merge its synthetic clock with ETW/Tracy clocks without measured anchors.\n"
                << "Pre-trigger coverage is coarse and bounded by retained history; detailed_pre_trigger=false.\n"
                << "Pending scope-start records identify incomplete coverage; a later valid event with the same ID completes that scope.\n"
                << "session.json is authoritative; CSV text beginning with spreadsheet formula characters is escaped.\n";
        }
        for (auto const* name : {"frames.csv", "events.csv", "timeline.pftrace", "README.txt"}) {
            std::filesystem::rename(directory / (std::string(name) + ".part"), directory / name);
        }
        std::filesystem::rename(directory / "session.json.part", directory / "session.json");
        if (session.complete) {
            std::filesystem::remove(directory / "incomplete.json");
        } else {
            auto marker = output(directory / "incomplete.json");
            marker << Json{{"format", "tajs.diagnostics.partial"},
                           {"complete", false},
                           {"reason", "Native capture coverage is incomplete; inspect with --allow-incomplete"}}
                          .dump();
        }
    } catch (std::exception const& error) {
        try {
            auto marker = output(directory / "incomplete.json");
            marker << Json{{"format", "tajs.diagnostics.partial"}, {"complete", false}, {"error", error.what()}}.dump();
        } catch (...) {
        }
        throw;
    }
}

SessionData read_session(std::filesystem::path const& input, std::uint64_t byte_limit, bool allow_incomplete) {
    using namespace session_json;
    auto const path = std::filesystem::is_directory(input) ? input / "session.json" : input;
    bool const incomplete_marker = path.filename() == "session.json" && std::filesystem::exists(path.parent_path() / "incomplete.json");
    if (!allow_incomplete && incomplete_marker) {
        throw std::invalid_argument("Session export is incomplete; use explicit recovery of a complete session.json.part file.");
    }
    auto const size = std::filesystem::file_size(path);
    if (size == 0 || size > byte_limit || size > 1024ULL * 1024 * 1024 || size > std::numeric_limits<std::size_t>::max()) {
        throw std::invalid_argument("Session file exceeds the configured byte bound or is empty.");
    }
    std::ifstream file(path, std::ios::binary);
    file.exceptions(std::ios::badbit | std::ios::failbit);
    std::string source(static_cast<std::size_t>(size), '\0');
    file.read(source.data(), static_cast<std::streamsize>(size));
    if (file.rdbuf()->sgetc() != std::char_traits<char>::eof()) {
        throw std::invalid_argument("Session file changed during reading.");
    }
    std::vector<std::set<std::string>> keys(65);
    Json const                         document = Json::parse(source, [&keys](int depth, Json::parse_event_t event, Json& value) {
        if (depth < 0 || depth > 64) {
            throw std::invalid_argument("Session JSON exceeds the nesting bound.");
        }
        auto const index = static_cast<std::size_t>(depth);
        if (event == Json::parse_event_t::object_start) {
            keys.at(index).clear();
        }
        if (event == Json::parse_event_t::key && (index == 0 || !keys.at(index - 1).insert(value.get<std::string>()).second)) {
            throw std::invalid_argument("Duplicate session JSON field.");
        }
        return true;
    });
    fields(document, {"format",
                      "version",
                      "id",
                      "manifest",
                      "settings",
                      "clock_name",
                      "clock_domain",
                      "clock_frequency",
                      "begin",
                      "trigger",
                      "end",
                      "complete",
                      "truncated",
                      "coarse_pre_trigger",
                      "detailed_pre_trigger",
                      "dropped_events",
                      "dropped_frames",
                      "statistics_begin",
                      "statistics_end",
                      "events",
                      "frames"});
    if (string(document.at("format")) != "tajs.diagnostics.session" ||
        unsigned_number<std::uint32_t>(document.at("version")) != session_schema_version) {
        throw std::invalid_argument("Unsupported diagnostics session schema. No implicit future-version fallback.");
    }
    SessionData result;
    result.id = unsigned_number(document.at("id"));
    result.manifest = decode_manifest(document.at("manifest"));
    result.settings = decode_settings(document.at("settings"));
    result.clock_name = string(document.at("clock_name"), 256);
    result.clock_domain = unsigned_number<std::uint32_t>(document.at("clock_domain"));
    result.clock_frequency = unsigned_number(document.at("clock_frequency"));
    result.begin = unsigned_number(document.at("begin"));
    result.trigger = unsigned_number(document.at("trigger"));
    result.end = unsigned_number(document.at("end"));
    result.complete = document.at("complete").get<bool>() && !incomplete_marker;
    result.truncated = document.at("truncated").get<bool>();
    result.coarse_pre_trigger = document.at("coarse_pre_trigger").get<bool>();
    result.detailed_pre_trigger = document.at("detailed_pre_trigger").get<bool>();
    result.dropped_events = unsigned_number(document.at("dropped_events"));
    result.dropped_frames = unsigned_number(document.at("dropped_frames"));
    result.statistics_begin = decode_statistics(document.at("statistics_begin"));
    result.statistics_end = decode_statistics(document.at("statistics_end"));
    if ((!result.complete && !allow_incomplete) || result.id == 0 || result.clock_domain == 0 || result.clock_frequency == 0 ||
        result.end < result.begin || result.trigger < result.begin || result.trigger > result.end || result.detailed_pre_trigger) {
        throw std::invalid_argument("Incomplete session or invalid identity, clock, range or native coverage claim.");
    }
    auto const& events = document.at("events");
    auto const& frames = document.at("frames");
    if (!events.is_array() || !frames.is_array() || events.size() > result.settings.capture_event_limit ||
        frames.size() > result.settings.capture_frame_limit) {
        throw std::invalid_argument("Session record count exceeds its bound.");
    }
    std::uint64_t previous = 0;
    result.events.reserve(events.size());
    for (auto const& event : events) {
        auto record = decode_event(event);
        if (record.sequence <= previous || record.clock_domain != result.clock_domain) {
            throw std::invalid_argument("Unordered event sequence or foreign CPU clock domain.");
        }
        previous = record.sequence;
        result.events.push_back(record);
    }
    previous = 0;
    result.frames.reserve(frames.size());
    for (auto const& frame : frames) {
        auto record = decode_frame(frame);
        if (record.sequence <= previous) {
            throw std::invalid_argument("Unordered frame sequence.");
        }
        previous = record.sequence;
        result.frames.push_back(record);
    }
    return result;
}
} // namespace tajs::diagnostics
