#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#if defined(TAJS_TRACY_ENABLED)
#include <tracy/Tracy.hpp>
#endif

namespace tajs::diagnostics {
using Id = std::uint64_t;
using Tick = std::uint64_t;

template <std::size_t Size> constexpr std::string_view text_view(std::array<char, Size> const& text) noexcept {
    std::string_view const bounded(text.data(), text.size());
    return bounded.substr(0, bounded.find('\0'));
}

enum class Status : std::uint8_t { Valid, Pending, NotRecorded, Unsupported, Cached, Canceled, Dropped, Error };
enum class PublicationStage : std::uint8_t { None, Queued, Replaced, Accepted, Abandoned, Failed, Recorded, Retired, Executed, Fenced };
struct PublicationFailureRecord;
enum class EventKind : std::uint8_t {
    CpuSpan,
    Instant,
    Counter,
    Lifecycle,
    CpuWait,
    GpuDependency,
    GpuPass,
    Submission,
    Presentation,
    Resource,
    Telemetry,
    Diagnostic,
    ClockCalibration,
    AsyncBegin,
    AsyncEnd
};
enum class Category : std::uint8_t {
    General,
    Startup,
    Editor,
    Scene,
    Asset,
    Shader,
    Pipeline,
    Render,
    Submit,
    Wait,
    Present,
    Memory,
    Device,
    Capture
};

// Providers must remain alive for the process. Install before starting worker threads.
// Raw ticks are meaningful only with this domain and frequency; Tracy has its own clock.
struct ClockProvider {
    Tick (*read)() noexcept = nullptr;
    std::uint64_t frequency = 1'000'000'000;
    std::uint32_t domain = 1;
    char const*   name = "steady_clock";
};
bool install_clock(ClockProvider provider) noexcept;
ClockProvider clock_provider() noexcept;
Tick now() noexcept;
double milliseconds(Tick begin, Tick end) noexcept;
Id next_id() noexcept;
std::uint64_t thread_id() noexcept;
void name_thread(std::string_view name) noexcept;
std::string_view status_name(Status value) noexcept;
std::string_view event_kind_name(EventKind value) noexcept;
std::string_view category_name(Category value) noexcept;

struct Settings {
    bool          enabled = true;
    bool          cpu_scopes = true;
    bool          sparse_events = true;
    bool          tracy_cpu = true;
    bool          measure_observer_cost = true;
    std::uint32_t event_capacity = 8192;
    std::uint32_t frame_capacity = 2048;
    std::uint32_t capture_event_limit = 262144;
    std::uint32_t capture_frame_limit = 65536;
    std::uint32_t pre_trigger_ms = 5000;
    std::uint32_t post_trigger_ms = 2000;
    double        spike_threshold_ms = 50.0;
};
void validate_settings(Settings const& settings);

// Fixed-size producer payload. Strings are copied, never borrowed across threads.
// Span elapsed time includes scheduling and waits. GPU timestamps stay in payload
// with their own clock information; begin/end always use the CPU clock domain.
struct Event {
    std::uint64_t                sequence = 0;
    Id                           id = 0;
    Id                           parent_id = 0;
    Id                           related_id = 0;
    Id                           frame_id = 0;
    Tick                         begin = 0;
    Tick                         end = 0;
    std::uint64_t                thread = 0;
    std::uint32_t                clock_domain = 0;
    EventKind                    kind = EventKind::Instant;
    Category                     category = Category::General;
    Status                       status = Status::Valid;
    bool                         text_truncated = false;
    bool                         boundary_truncated = false;
    PublicationStage             publication = PublicationStage::None;
    Status                       gpu_status = Status::NotRecorded;
    double                       value = 0.0;
    std::array<std::uint64_t, 4> payload{};
    std::array<char, 96>         label{};
    std::array<char, 256>        detail{};
    std::array<char, 24>         unit{};
};

Event make_event(EventKind kind, Category category, std::string_view label, std::string_view detail = {}) noexcept;
void set_detail(Event& event, std::string_view detail) noexcept;
void set_unit(Event& event, std::string_view unit) noexcept;

// One immutable measurement of one declared signal. Do not copy UI cadence into
// scene/GPU/display fields. Reused scene images are explicit, not new scene frames.
enum class FrameKind : std::uint8_t { Editor, Scene, Composition, Present, Display };
struct FrameSummary {
    std::uint64_t sequence = 0;
    Id            id = 0;
    Id            view_id = 0;
    Id            host_id = 0;
    Id            update_id = 0;
    Id            project_generation = 0;
    Id            renderer_id = 0;
    Id            recording_id = 0;
    Id            submission_id = 0;
    std::uint64_t fence_value = 0;
    Id            scene_image_id = 0;
    Id            source_frame_id = 0;
    Id            settings_revision = 0;
    // Nonzero effective-render hash is separate from the host's local revision.
    // Zero retains legacy sessions whose settings_revision carried this hash.
    Id                   render_settings_identity = 0;
    Id                   scene_revision = 0;
    Id                   camera_revision = 0;
    Tick                 begin = 0;
    Tick                 end = 0;
    FrameKind            kind = FrameKind::Editor;
    Status               status = Status::Valid;
    Status               gpu_status = Status::NotRecorded;
    bool                 reused_image = false;
    bool                 generated = false;
    double               cpu_elapsed_ms = 0.0;
    double               gpu_elapsed_ms = 0.0;
    std::uint32_t        width = 0;
    std::uint32_t        height = 0;
    std::uint64_t        sample_begin = 0;
    std::uint64_t        sample_end = 0;
    std::array<char, 64> label{};
};

struct Statistics {
    std::uint64_t events_published = 0;
    std::uint64_t frames_published = 0;
    std::uint64_t events_overwritten = 0;
    std::uint64_t frames_overwritten = 0;
    std::uint64_t contention_drops = 0;
    std::uint64_t text_truncations = 0;
    std::uint64_t observer_calls = 0;
    // Measured staging insertion interval only, not total profiler overhead.
    // A/B instrumentation-disabled runs remain necessary for overhead budgets.
    std::uint64_t observer_ticks = 0;
    std::uint64_t observer_max_ticks = 0;
    std::uint64_t configuration_generation = 0;
    std::uint64_t event_contention_drops = 0;
    std::uint64_t frame_contention_drops = 0;
    std::uint64_t event_queue_overflows = 0;
    std::uint64_t frame_queue_overflows = 0;
    std::uint64_t event_staging_capacity = 4096;
    std::uint64_t frame_staging_capacity = 1024;
    std::uint64_t events_collected = 0;
    std::uint64_t frames_collected = 0;
    std::uint64_t collector_calls = 0;
    // Consumer drain wall time only; excludes sleep, history copies and export.
    std::uint64_t collector_ticks = 0;
    std::uint64_t collector_max_ticks = 0;
    bool          background_collection = false;
    std::uint32_t collector_interval_ms = 0;
};
// A bounded observation of producer reservations, not all externally supplied
// timestamps. Work first published after this cut can belong to a later capture.
struct PublicationCut {
    Tick          captured_at = 0;
    std::uint64_t event_sequence = 0;
    std::uint64_t frame_sequence = 0;
};
struct Snapshot {
    Settings      settings;
    Statistics    statistics;
    ClockProvider clock;
    Tick          captured_at = 0;
    // Last FIFO positions drained or intentionally discarded by clear(). These
    // never skip an in-flight producer outside that explicit discard watermark.
    std::uint64_t             event_cursor = 0;
    std::uint64_t             frame_cursor = 0;
    PublicationCut            publication_cut;
    std::vector<Event>        events;
    std::vector<FrameSummary> frames;
};

// Bytes requested by the recorder, excluding allocator metadata and process residency.
struct RecorderStorage {
    std::size_t implementation_bytes = 0; // Fixed staging queues are inline in this allocation.
    std::size_t history_live_bytes = 0;
    std::size_t history_peak_bytes = 0; // Includes overlapping buffers during reconfiguration.
    std::size_t history_allocations = 0;
};

class Recorder {
public:
    static constexpr std::size_t event_staging_capacity = 4096;
    static constexpr std::size_t frame_staging_capacity = 1024;
    Recorder();
    // Global recorder enables the 10ms background collector. Local/test recorders
    // opt in explicitly; destruction stops and joins it before releasing storage.
    explicit Recorder(Settings const& settings, bool background_collection = false);
    ~Recorder();
    Recorder(Recorder const&) = delete;
    Recorder& operator=(Recorder const&) = delete;
    // Control-thread operation. Retains the newest bounded history and accounts
    // for records evicted by a capacity reduction; startup history survives.
    void configure(Settings const& settings);
    Settings settings() const;
    bool enabled() const noexcept;
    bool scopes_enabled() const noexcept;
    bool tracy_enabled() const noexcept;
    bool publish(Event event) noexcept;
    bool publish(FrameSummary frame) noexcept;
    // Drains staged records and copies retained history on the control caller.
    // No snapshot/configuration lock is acquired by producers. Newer-than is exclusive.
    Snapshot snapshot(std::uint64_t event_after = 0, std::uint64_t frame_after = 0) const;
    PublicationFailureRecord publication_failure() const;
    PublicationCut publication_cut() const noexcept;
    Statistics statistics() const noexcept;
    RecorderStorage storage() const;
    // Discards history plus all reservations observed at this control boundary,
    // including any producer that finishes publishing that reservation later.
    void clear();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
Recorder& recorder();
bool record(Event event) noexcept;
bool record(FrameSummary frame) noexcept;
void instant(std::string_view label, Category category = Category::General, std::string_view detail = {}, Id related_id = 0) noexcept;
void counter(std::string_view label, double value, std::string_view unit = {}, Category category = Category::General, Id related_id = 0,
             Status status = Status::Valid) noexcept;
void frame_mark(char const* name = nullptr) noexcept;
bool tracy_compiled() noexcept;
bool tracy_connected() noexcept;
// On-demand epoch advances on every connection, including one that begins and
// ends between collector polls. Zero when Tracy is not compiled.
std::uint64_t tracy_connection_generation() noexcept;

class Scope {
public:
    explicit Scope(std::string_view label, Category category = Category::General, Id related_id = 0, EventKind kind = EventKind::CpuSpan,
                   Recorder* destination = nullptr) noexcept;
    ~Scope();
    Scope(Scope const&) = delete;
    Scope& operator=(Scope const&) = delete;
    Id id() const noexcept { return event_.id; }
    void status(Status value) noexcept { event_.status = value; }
    void detail(std::string_view value) noexcept { set_detail(event_, value); }

private:
    Recorder* destination_ = nullptr;
    Event     event_;
    Id        previous_parent_ = 0;
};
} // namespace tajs::diagnostics

#define TAJS_DIAGNOSTICS_JOIN_IMPL(a, b) a##b
#define TAJS_DIAGNOSTICS_JOIN(a, b) TAJS_DIAGNOSTICS_JOIN_IMPL(a, b)
#if defined(TAJS_TRACY_ENABLED)
#define TAJS_DIAGNOSTICS_TRACY_SCOPE(name) ZoneNamedN(TAJS_DIAGNOSTICS_JOIN(tajs_tracy_, __LINE__), name, tajs::diagnostics::recorder().tracy_enabled())
#else
#define TAJS_DIAGNOSTICS_TRACY_SCOPE(name)
#endif
// Labels used by these macros must be string literals (Tracy source locations).
#define TAJS_PROFILE_SCOPE_CATEGORY(name, category) \
    TAJS_DIAGNOSTICS_TRACY_SCOPE(name); \
    tajs::diagnostics::Scope TAJS_DIAGNOSTICS_JOIN(tajs_scope_, __LINE__)(name, category)
#define TAJS_PROFILE_SCOPE(name) TAJS_PROFILE_SCOPE_CATEGORY(name, tajs::diagnostics::Category::General)
#define TAJS_PROFILE_WAIT(name) \
    TAJS_DIAGNOSTICS_TRACY_SCOPE(name); \
    tajs::diagnostics::Scope TAJS_DIAGNOSTICS_JOIN(tajs_wait_, __LINE__)(name, tajs::diagnostics::Category::Wait, 0, tajs::diagnostics::EventKind::CpuWait)
