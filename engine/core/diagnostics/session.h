#pragma once

#include "engine/core/diagnostics/diagnostics.h"

#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <span>

namespace tajs::diagnostics {
inline constexpr std::uint32_t session_schema_version = 1;

// Host-supplied exact identities/configuration. Missing values remain missing;
// the exporter never invents a source revision, driver, workload or cache state.
struct CaptureManifest {
    std::string                                     application = "TajsEngine";
    std::string                                     session_name;
    std::map<std::string, std::string, std::less<>> metadata;
    std::map<std::string, std::string, std::less<>> workload;
    std::map<std::string, std::string, std::less<>> instrumentation;
    std::vector<std::string>                        artifacts;

    // These are capture-local selectors. Retain all raw events, but never
    // fold another document or a thumbnail into selected viewport statistics.
    [[nodiscard]] bool includes_view(FrameSummary const& frame) const {
        auto const view = metadata.find("profile_view");
        auto const host = metadata.find("profile_host");
        return (view == metadata.end() || view->second == std::to_string(frame.view_id)) &&
               (host == metadata.end() || host->second == std::to_string(frame.host_id));
    }
};
enum class SessionState : std::uint8_t { Idle, Recording, PostTrigger, Exporting, Complete, Failed };
struct CaptureWindow {
    Tick begin = 0;
    Tick end = 0;
    // Immutable collected records, after final publication/time cuts. The view
    // is valid only for the finalizer callback; do not retain these references.
    std::span<FrameSummary const> frames;
};
struct SessionRequest {
    std::filesystem::path directory;
    CaptureManifest       manifest;
    // Zero means manual stop; a nonzero duration is also a hard stop for headless use.
    std::uint32_t duration_ms = 0;
    bool          include_pre_trigger = false;
    std::uint32_t pre_trigger_ms = 0;  // zero uses Recorder settings
    std::uint32_t post_trigger_ms = 0; // zero uses Recorder settings
    // Optional worker-only enrichment. It runs after retaining the initial
    // snapshot, before draining further records; observer I/O is disclosed.
    std::function<void(CaptureManifest&)> enrich_manifest;
    // Optional worker-only finalization from immutable/thread-safe completion
    // records. Callers must not capture editor/renderer objects with shorter lives.
    std::function<void(CaptureManifest&, CaptureWindow const&)> finalize_manifest;
};
struct SessionProgress {
    SessionState          state = SessionState::Idle;
    Id                    session_id = 0;
    Tick                  begin = 0;
    Tick                  end = 0;
    std::uint64_t         event_count = 0;
    std::uint64_t         frame_count = 0;
    std::uint64_t         dropped_events = 0;
    std::uint64_t         dropped_frames = 0;
    bool                  truncated = false;
    bool                  detailed_pre_trigger = false; // native exports are coarse, independent of Tracy
    std::filesystem::path directory;
    std::string           error;
};
struct SessionData {
    std::uint32_t             version = session_schema_version;
    Id                        id = 0;
    CaptureManifest           manifest;
    Settings                  settings;
    std::string               clock_name;
    std::uint32_t             clock_domain = 0;
    std::uint64_t             clock_frequency = 0;
    Tick                      begin = 0;
    Tick                      trigger = 0;
    Tick                      end = 0;
    bool                      complete = true;
    bool                      truncated = false;
    bool                      coarse_pre_trigger = false;
    bool                      detailed_pre_trigger = false;
    std::uint64_t             dropped_events = 0;
    std::uint64_t             dropped_frames = 0;
    Statistics                statistics_begin;
    Statistics                statistics_end;
    std::vector<Event>        events;
    std::vector<FrameSummary> frames;
};

class SessionRecorder {
public:
    explicit SessionRecorder(Recorder& source);
    ~SessionRecorder();
    SessionRecorder(SessionRecorder const&) = delete;
    SessionRecorder& operator=(SessionRecorder const&) = delete;
    // Control-thread only. Export/collection is asynchronous; existing dirs are rejected.
    bool start(SessionRequest request, std::string* error = nullptr);
    bool trigger(SessionRequest request, std::string* error = nullptr);
    void stop() noexcept;
    SessionProgress progress() const;
    // Shutdown/tests only. Never call from rendering or UI frame callbacks.
    void wait();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
SessionRecorder& sessions();
std::string_view session_state_name(SessionState state) noexcept;

// Synchronous worker/CLI operations, never hot-path. Strict bounded input parsing.
void export_session(SessionData const& session, std::filesystem::path const& directory);
// Incomplete input may be inspected explicitly, but is never comparable.
SessionData read_session(std::filesystem::path const& path, std::uint64_t byte_limit = 128ULL * 1024 * 1024, bool allow_incomplete = false);
struct Distribution {
    std::uint64_t count = 0;
    double        mean = 0.0;
    double        median = 0.0;
    double        p95 = 0.0;
    double        p99 = 0.0;
    double        minimum = 0.0;
    double        maximum = 0.0;
    bool          tails_sufficient = false;
};
Distribution distribution(std::vector<double> samples);
struct MetricComparison {
    std::string           metric;
    Distribution          before;
    Distribution          after;
    double                median_delta = 0.0;
    std::optional<double> median_delta_percent;
};
struct SessionComparison {
    bool            comparable = false;
    CaptureManifest before_manifest;
    CaptureManifest after_manifest;
    // Informative build/code identity changes; these do not by themselves make
    // a same-workload before/after code comparison invalid.
    std::vector<std::string>      identity_changes;
    std::vector<std::string>      differences;
    std::vector<MetricComparison> metrics;
};
SessionComparison compare_sessions(SessionData const& before, SessionData const& after);
std::string comparison_json(SessionComparison const& comparison);
} // namespace tajs::diagnostics
