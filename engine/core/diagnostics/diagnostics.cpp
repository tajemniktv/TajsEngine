#include "engine/core/diagnostics/diagnostics.h"
#include "engine/core/diagnostics/publication.h"
#include "engine/core/diagnostics/staging_queue.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <format>
#include <memory_resource>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace tajs::diagnostics {
namespace {
Tick steady_ticks() noexcept {
    return static_cast<Tick>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}
ClockProvider     provider{steady_ticks, 1'000'000'000, 1, "steady_clock"};
std::atomic<bool> clock_used{false};
std::atomic<Id>   identity{1};
thread_local Id   current_parent = 0;

template <std::size_t Size> bool copy_text(std::array<char, Size>& destination, std::string_view text) noexcept {
    auto count = std::min(text.size(), Size - 1);
    // Paths and labels are UTF-8. Do not leave a partial code point for the
    // strict JSON exporter when the byte capacity cuts a multibyte character.
    while (count != 0 && count < text.size() && (static_cast<unsigned char>(text[count]) & 0xc0U) == 0x80U) {
        --count;
    }
    if (count != 0) {
        std::memcpy(destination.data(), text.data(), count);
    }
    destination[count] = '\0';
    return count != text.size();
}
template <typename T> void update_max(std::atomic<T>& target, T value) noexcept {
    auto previous = target.load(std::memory_order_relaxed);
    while (previous < value && !target.compare_exchange_weak(previous, value, std::memory_order_relaxed)) {
    }
}
} // namespace

bool install_clock(ClockProvider value) noexcept {
    if (!value.read || !value.name || value.frequency == 0 || value.domain == 0 || clock_used.load(std::memory_order_acquire)) {
        return false;
    }
    provider = value;
    return true;
}
ClockProvider clock_provider() noexcept {
    clock_used.store(true, std::memory_order_release);
    return provider;
}
Tick now() noexcept {
    clock_used.store(true, std::memory_order_release);
    return provider.read();
}
double milliseconds(Tick begin, Tick end) noexcept {
    return end >= begin ? static_cast<double>(end - begin) * 1000.0 / static_cast<double>(provider.frequency) : 0.0;
}
Id next_id() noexcept { return identity.fetch_add(1, std::memory_order_relaxed); }
std::uint64_t thread_id() noexcept {
    // Process-local stable identity, deliberately not claimed to be an OS TID.
    thread_local auto const id = next_id();
    return id;
}
void name_thread(std::string_view name) noexcept {
    instant("Thread name", Category::General, name, thread_id());
#if defined(TAJS_TRACY_ENABLED)
    if (TracyIsStarted) {
        std::array<char, 96> copy{};
        copy_text(copy, name);
        tracy::SetThreadName(copy.data());
    }
#endif
}
std::string_view status_name(Status value) noexcept {
    constexpr std::array names{"valid", "pending", "not_recorded", "unsupported", "cached", "canceled", "dropped", "error"};
    auto const           index = static_cast<std::size_t>(value);
    return index < names.size() ? names[index] : "error";
}
std::string_view event_kind_name(EventKind value) noexcept {
    constexpr std::array names{"cpu_span",       "instant",    "counter",           "lifecycle",    "cpu_wait",
                               "gpu_dependency", "gpu_pass",   "submission",        "presentation", "resource",
                               "telemetry",      "diagnostic", "clock_calibration", "async_begin",  "async_end"};
    auto const           index = static_cast<std::size_t>(value);
    return index < names.size() ? names[index] : "diagnostic";
}
std::string_view category_name(Category value) noexcept {
    constexpr std::array names{"general", "startup", "editor", "scene",   "asset",  "shader", "pipeline",
                               "render",  "submit",  "wait",   "present", "memory", "device", "capture"};
    auto const           index = static_cast<std::size_t>(value);
    return index < names.size() ? names[index] : "general";
}
void validate_settings(Settings const& settings) {
    if (settings.event_capacity < 16 || settings.event_capacity > 262144 || settings.frame_capacity < 16 ||
        settings.frame_capacity > 65536 || settings.capture_event_limit < 16 || settings.capture_event_limit > 1048576 ||
        settings.capture_frame_limit < 16 || settings.capture_frame_limit > 262144 || settings.pre_trigger_ms > 600000 ||
        settings.post_trigger_ms > 600000 || !std::isfinite(settings.spike_threshold_ms) || settings.spike_threshold_ms <= 0.0) {
        throw std::invalid_argument("Diagnostics capacities/windows/threshold are outside supported bounded ranges.");
    }
}
Event make_event(EventKind kind, Category category, std::string_view label, std::string_view detail) noexcept {
    Event event;
    event.id = next_id();
    event.parent_id = current_parent;
    event.begin = now();
    event.end = event.begin;
    event.thread = thread_id();
    event.clock_domain = provider.domain;
    event.kind = kind;
    event.category = category;
    event.text_truncated = copy_text(event.label, label);
    set_detail(event, detail);
    return event;
}
void set_detail(Event& event, std::string_view detail) noexcept { event.text_truncated |= copy_text(event.detail, detail); }
void set_unit(Event& event, std::string_view unit) noexcept { event.text_truncated |= copy_text(event.unit, unit); }

namespace {
class HistoryStorage final : public std::pmr::memory_resource {
public:
    RecorderStorage read(std::size_t implementation_bytes) const {
        std::lock_guard lock(mutex_);
        return {implementation_bytes, live_, peak_, allocations_};
    }

private:
    void* do_allocate(std::size_t bytes, std::size_t alignment) override {
        std::lock_guard lock(mutex_);
        auto* const     result = std::pmr::new_delete_resource()->allocate(bytes, alignment);
        live_ += bytes;
        peak_ = std::max(peak_, live_);
        ++allocations_;
        return result;
    }

    void do_deallocate(void* pointer, std::size_t bytes, std::size_t alignment) override {
        std::lock_guard lock(mutex_);
        std::pmr::new_delete_resource()->deallocate(pointer, bytes, alignment);
        live_ -= bytes;
    }

    bool do_is_equal(std::pmr::memory_resource const& other) const noexcept override { return this == &other; }

    mutable std::mutex mutex_;
    std::size_t        live_ = 0;
    std::size_t        peak_ = 0;
    std::size_t        allocations_ = 0;
};
} // namespace

struct Recorder::Impl {
    explicit Impl(bool background) : background_collection(background) {}
    mutable std::mutex                                                   consumer_mutex;
    Settings                                                             settings;
    PublicationFailureRecord                                             publications;
    detail::StagingQueue<Event, Recorder::event_staging_capacity>        event_queue;
    detail::StagingQueue<FrameSummary, Recorder::frame_staging_capacity> frame_queue;
    HistoryStorage                                                       history_storage;
    std::pmr::vector<Event>                                              events{&history_storage};
    std::pmr::vector<FrameSummary>                                       frames{&history_storage};
    std::size_t                                                          event_head = 0;
    std::size_t                                                          event_size = 0;
    std::size_t                                                          frame_head = 0;
    std::size_t                                                          frame_size = 0;
    std::atomic<bool>                                                    enabled{true};
    std::atomic<bool>                                                    scopes{true};
    std::atomic<bool>                                                    sparse{true};
    std::atomic<bool>                                                    tracy{true};
    std::atomic<bool>                                                    measure{true};
    std::atomic<std::uint64_t>                                           events_published{0};
    std::atomic<std::uint64_t>                                           frames_published{0};
    std::atomic<std::uint64_t>                                           events_overwritten{0};
    std::atomic<std::uint64_t>                                           frames_overwritten{0};
    std::atomic<std::uint64_t>                                           event_queue_overflows{0};
    std::atomic<std::uint64_t>                                           frame_queue_overflows{0};
    std::atomic<std::uint64_t>                                           text_truncations{0};
    std::atomic<std::uint64_t>                                           observer_calls{0};
    std::atomic<std::uint64_t>                                           observer_ticks{0};
    std::atomic<std::uint64_t>                                           observer_max_ticks{0};
    std::atomic<std::uint64_t>                                           generation{0};
    std::atomic<std::uint64_t>                                           events_collected{0};
    std::atomic<std::uint64_t>                                           frames_collected{0};
    std::atomic<std::uint64_t>                                           collector_calls{0};
    std::atomic<std::uint64_t>                                           collector_ticks{0};
    std::atomic<std::uint64_t>                                           collector_max_ticks{0};
    std::uint64_t                                                        event_discard_through = 0;
    std::uint64_t                                                        frame_discard_through = 0;
    bool const                                                           background_collection;
    std::mutex                                                           collector_wait_mutex;
    std::condition_variable_any                                          collector_wake;
    // Last member: stop/join happens before queues, history and mutex destruction.
    std::jthread collector;

    // Control callers and the background worker serialize with consumer_mutex. The bounded
    // iteration count prevents a continuously active producer from keeping a
    // control operation in the drain loop indefinitely.
    void drain() noexcept {
        Tick const observed = measure.load(std::memory_order_relaxed) ? now() : 0;
        if (!events.empty()) {
            Event event;
            for (std::size_t count = 0; count < Recorder::event_staging_capacity && event_queue.pop(event); ++count) {
                if (event.sequence <= event_discard_through) {
                    continue;
                }
                if (event.publication != PublicationStage::None) {
                    publications.observe(event);
                }
                events[event_head] = event;
                event_head = (event_head + 1) % events.size();
                if (event_size == events.size()) {
                    events_overwritten.fetch_add(1, std::memory_order_relaxed);
                } else {
                    ++event_size;
                }
            }
        }
        if (!frames.empty()) {
            FrameSummary frame;
            for (std::size_t count = 0; count < Recorder::frame_staging_capacity && frame_queue.pop(frame); ++count) {
                if (frame.sequence <= frame_discard_through) {
                    continue;
                }
                frames[frame_head] = frame;
                frame_head = (frame_head + 1) % frames.size();
                if (frame_size == frames.size()) {
                    frames_overwritten.fetch_add(1, std::memory_order_relaxed);
                } else {
                    ++frame_size;
                }
            }
        }
        events_collected.store(event_queue.consumed_sequence(), std::memory_order_relaxed);
        frames_collected.store(frame_queue.consumed_sequence(), std::memory_order_relaxed);
        collector_calls.fetch_add(1, std::memory_order_relaxed);
        if (observed != 0) {
            auto const end = now();
            auto const elapsed = end >= observed ? end - observed : 0;
            collector_ticks.fetch_add(elapsed, std::memory_order_relaxed);
            update_max(collector_max_ticks, elapsed);
        }
    }
    void collect_background(std::stop_token stop) {
        std::unique_lock wait_lock(collector_wait_mutex);
        while (!stop.stop_requested()) {
            wait_lock.unlock();
            {
                std::lock_guard consumer_lock(consumer_mutex);
                drain();
            }
            wait_lock.lock();
            collector_wake.wait_for(wait_lock, stop, std::chrono::milliseconds(10), [] { return false; });
        }
        wait_lock.unlock();
        // One bounded final drain; a preempted publisher never delays shutdown.
        std::lock_guard consumer_lock(consumer_mutex);
        drain();
    }
    void observe(Tick begin) noexcept {
        if (begin == 0) {
            return;
        }
        Tick const end = now();
        auto const elapsed = end >= begin ? end - begin : 0;
        observer_calls.fetch_add(1, std::memory_order_relaxed);
        observer_ticks.fetch_add(elapsed, std::memory_order_relaxed);
        update_max(observer_max_ticks, elapsed);
    }
};
Recorder::Recorder() : Recorder(Settings{}) {}
Recorder::Recorder(Settings const& settings, bool background_collection) : impl_(std::make_unique<Impl>(background_collection)) {
    configure(settings);
    if (background_collection) {
        impl_->collector = std::jthread([implementation = impl_.get()](std::stop_token stop) { implementation->collect_background(stop); });
    }
}
Recorder::~Recorder() = default;
void Recorder::configure(Settings const& settings) {
    validate_settings(settings);
    std::pmr::vector<Event>        events(settings.event_capacity, &impl_->history_storage);
    std::pmr::vector<FrameSummary> frames(settings.frame_capacity, &impl_->history_storage);
    std::lock_guard                consumer_lock(impl_->consumer_mutex);
    impl_->drain();
    auto const retained_events = std::min(events.size(), impl_->event_size);
    auto const retained_frames = std::min(frames.size(), impl_->frame_size);
    for (std::size_t index = 0; index < retained_events; ++index) {
        auto const source = (impl_->event_head + impl_->events.size() - retained_events + index) % impl_->events.size();
        events[index] = impl_->events[source];
    }
    for (std::size_t index = 0; index < retained_frames; ++index) {
        auto const source = (impl_->frame_head + impl_->frames.size() - retained_frames + index) % impl_->frames.size();
        frames[index] = impl_->frames[source];
    }
    impl_->events_overwritten.fetch_add(impl_->event_size - retained_events, std::memory_order_relaxed);
    impl_->frames_overwritten.fetch_add(impl_->frame_size - retained_frames, std::memory_order_relaxed);
    if (impl_->settings.enabled != settings.enabled || impl_->settings.sparse_events != settings.sparse_events) {
        // A disabled interval can hide retirements. Never re-label stale work as pending.
        impl_->publications = {};
    }
    impl_->settings = settings;
    impl_->events.swap(events);
    impl_->frames.swap(frames);
    impl_->event_size = retained_events;
    impl_->frame_size = retained_frames;
    impl_->event_head = retained_events % impl_->events.size();
    impl_->frame_head = retained_frames % impl_->frames.size();
    impl_->enabled.store(settings.enabled, std::memory_order_relaxed);
    impl_->scopes.store(settings.cpu_scopes, std::memory_order_relaxed);
    impl_->sparse.store(settings.sparse_events, std::memory_order_relaxed);
    impl_->tracy.store(settings.tracy_cpu, std::memory_order_relaxed);
    impl_->measure.store(settings.measure_observer_cost, std::memory_order_relaxed);
    impl_->generation.fetch_add(1, std::memory_order_relaxed);
}
RecorderStorage Recorder::storage() const { return impl_->history_storage.read(sizeof(Impl)); }
Settings Recorder::settings() const {
    std::lock_guard lock(impl_->consumer_mutex);
    return impl_->settings;
}
bool Recorder::enabled() const noexcept { return impl_->enabled.load(std::memory_order_relaxed); }
bool Recorder::scopes_enabled() const noexcept { return enabled() && impl_->scopes.load(std::memory_order_relaxed); }
bool Recorder::tracy_enabled() const noexcept {
#if defined(TAJS_TRACY_ENABLED)
    if (!TracyIsStarted) {
        return false;
    }
#endif
    return enabled() && impl_->tracy.load(std::memory_order_relaxed);
}
bool Recorder::publish(Event event) noexcept {
    if (!enabled() ||
        ((event.kind == EventKind::CpuSpan || event.kind == EventKind::CpuWait) ? !scopes_enabled()
                                                                                : !impl_->sparse.load(std::memory_order_relaxed))) {
        return false;
    }
    Tick const observed = impl_->measure.load(std::memory_order_relaxed) ? now() : 0;
    if (event.id == 0) {
        event.id = next_id();
    }
    if (event.begin == 0) {
        event.begin = now();
    }
    if (event.end == 0) {
        event.end = event.begin;
    }
    if (event.thread == 0) {
        event.thread = thread_id();
    }
    if (event.clock_domain == 0) {
        event.clock_domain = provider.domain;
    }
    if (!std::isfinite(event.value) || event.end < event.begin) {
        event.status = Status::Error;
        event.value = 0.0;
        event.end = std::max(event.end, event.begin);
    }
    event.label.back() = event.detail.back() = event.unit.back() = '\0';
    if (event.text_truncated) {
        impl_->text_truncations.fetch_add(1, std::memory_order_relaxed);
    }
    bool const accepted = impl_->event_queue.push(event, impl_->events_published);
    if (!accepted) {
        impl_->event_queue_overflows.fetch_add(1, std::memory_order_relaxed);
    }
    impl_->observe(observed);
    return accepted;
}
bool Recorder::publish(FrameSummary frame) noexcept {
    if (!enabled()) {
        return false;
    }
    Tick const observed = impl_->measure.load(std::memory_order_relaxed) ? now() : 0;
    if (frame.id == 0) {
        frame.id = next_id();
    }
    if (frame.end == 0) {
        frame.end = now();
    }
    if (!std::isfinite(frame.cpu_elapsed_ms) || frame.cpu_elapsed_ms < 0.0 || frame.end < frame.begin) {
        frame.status = Status::Error;
        frame.cpu_elapsed_ms = 0.0;
        frame.end = std::max(frame.end, frame.begin);
    }
    if (!std::isfinite(frame.gpu_elapsed_ms) || frame.gpu_elapsed_ms < 0.0) {
        frame.gpu_status = Status::Error;
        frame.gpu_elapsed_ms = 0.0;
    }
    frame.label.back() = '\0';
    bool const accepted = impl_->frame_queue.push(frame, impl_->frames_published);
    if (!accepted) {
        impl_->frame_queue_overflows.fetch_add(1, std::memory_order_relaxed);
    }
    impl_->observe(observed);
    return accepted;
}
Snapshot Recorder::snapshot(std::uint64_t event_after, std::uint64_t frame_after) const {
    Snapshot result;
    // This lock serializes consumers only. Producers use fixed staging slots and
    // are unaffected by history copies, allocation, resizing or another reader.
    std::lock_guard consumer_lock(impl_->consumer_mutex);
    impl_->drain();
    result.settings = impl_->settings;
    result.statistics = statistics();
    result.clock = clock_provider();
    result.publication_cut = publication_cut();
    result.captured_at = result.publication_cut.captured_at;
    result.event_cursor = std::max(impl_->event_queue.consumed_sequence(), impl_->event_discard_through);
    result.frame_cursor = std::max(impl_->frame_queue.consumed_sequence(), impl_->frame_discard_through);
    result.events.reserve(static_cast<std::size_t>(
        std::min<std::uint64_t>(result.event_cursor > event_after ? result.event_cursor - event_after : 0, impl_->event_size)));
    result.frames.reserve(static_cast<std::size_t>(
        std::min<std::uint64_t>(result.frame_cursor > frame_after ? result.frame_cursor - frame_after : 0, impl_->frame_size)));
    auto copy_new = [](auto const& ring, auto head, auto size, std::uint64_t consumed, std::uint64_t after, auto& destination) {
        if (size == 0 || after >= consumed) {
            return;
        }
        auto const oldest = consumed - size + 1;
        auto const first = std::max(oldest, after + 1);
        auto       index = (head + ring.size() - size + static_cast<std::size_t>(first - oldest)) % ring.size();
        for (auto remaining = consumed - first + 1; remaining != 0; --remaining) {
            destination.push_back(ring[index]);
            index = (index + 1) % ring.size();
        }
    };
    copy_new(impl_->events, impl_->event_head, impl_->event_size, impl_->event_queue.consumed_sequence(), event_after, result.events);
    copy_new(impl_->frames, impl_->frame_head, impl_->frame_size, impl_->frame_queue.consumed_sequence(), frame_after, result.frames);
    return result;
}
PublicationFailureRecord Recorder::publication_failure() const {
    std::lock_guard consumer_lock(impl_->consumer_mutex);
    impl_->drain();
    auto result = impl_->publications;
    result.staging_drops = impl_->event_queue_overflows.load(std::memory_order_relaxed);
    return result;
}
PublicationCut Recorder::publication_cut() const noexcept {
    return {now(), impl_->event_queue.reserved_sequence(), impl_->frame_queue.reserved_sequence()};
}
Statistics Recorder::statistics() const noexcept {
    Statistics result;
    result.events_published = impl_->events_published.load(std::memory_order_relaxed);
    result.frames_published = impl_->frames_published.load(std::memory_order_relaxed);
    result.events_overwritten = impl_->events_overwritten.load(std::memory_order_relaxed);
    result.frames_overwritten = impl_->frames_overwritten.load(std::memory_order_relaxed);
    // Legacy contention fields remain zero: no producer takes a history lock.
    result.text_truncations = impl_->text_truncations.load(std::memory_order_relaxed);
    result.observer_calls = impl_->observer_calls.load(std::memory_order_relaxed);
    result.observer_ticks = impl_->observer_ticks.load(std::memory_order_relaxed);
    result.observer_max_ticks = impl_->observer_max_ticks.load(std::memory_order_relaxed);
    result.configuration_generation = impl_->generation.load(std::memory_order_relaxed);
    result.event_queue_overflows = impl_->event_queue_overflows.load(std::memory_order_relaxed);
    result.frame_queue_overflows = impl_->frame_queue_overflows.load(std::memory_order_relaxed);
    result.event_staging_capacity = event_staging_capacity;
    result.frame_staging_capacity = frame_staging_capacity;
    result.events_collected = impl_->events_collected.load(std::memory_order_relaxed);
    result.frames_collected = impl_->frames_collected.load(std::memory_order_relaxed);
    result.collector_calls = impl_->collector_calls.load(std::memory_order_relaxed);
    result.collector_ticks = impl_->collector_ticks.load(std::memory_order_relaxed);
    result.collector_max_ticks = impl_->collector_max_ticks.load(std::memory_order_relaxed);
    result.background_collection = impl_->background_collection;
    result.collector_interval_ms = impl_->background_collection ? 10 : 0;
    return result;
}
void Recorder::clear() {
    std::lock_guard consumer_lock(impl_->consumer_mutex);
    impl_->drain();
    impl_->event_discard_through = impl_->event_queue.reserved_sequence();
    impl_->frame_discard_through = impl_->frame_queue.reserved_sequence();
    impl_->event_size = impl_->frame_size = 0;
    impl_->publications = {};
    impl_->generation.fetch_add(1, std::memory_order_relaxed);
}
Recorder& recorder() {
    static Recorder instance(Settings{}, true);
    return instance;
}
void record_publication(PublicationKey key, PublicationStage stage, Recorder& destination, Id frame_id, Id recording_id,
                        std::uint32_t sample_begin, std::uint32_t sample_end, Status status, Status gpu_status) noexcept {
    constexpr std::array names{"",
                               "Publication.Queued",
                               "Publication.Replaced",
                               "Publication.Accepted",
                               "Publication.Abandoned",
                               "Publication.Failed",
                               "Publication.Recorded",
                               "Publication.Retired"};
    auto const           index = static_cast<std::size_t>(stage);
    if (!key.request_id || !destination.enabled() || !index || index >= names.size()) {
        return;
    }
    auto event = make_event(EventKind::Lifecycle, Category::Scene, names[index]);
    event.publication = stage;
    event.related_id = key.request_id;
    event.frame_id = frame_id;
    if (recording_id) {
        event.parent_id = recording_id;
    }
    event.payload = {key.world_id, key.view_id, key.source_revision, (Id{sample_begin} << 32) | sample_end};
    event.gpu_status = gpu_status;
    if (stage == PublicationStage::Queued || stage == PublicationStage::Recorded) {
        status = Status::Pending;
    } else if (stage == PublicationStage::Replaced || stage == PublicationStage::Abandoned) {
        status = Status::Canceled;
    } else if (stage == PublicationStage::Failed) {
        status = Status::Error;
    }
    event.status = status;
    static_cast<void>(destination.publish(event));
}

void PublicationFailureRecord::observe(Event const& event) noexcept {
    auto const stage = event.publication;
    if (stage == PublicationStage::Executed || stage == PublicationStage::Fenced) {
        // A host can record several independent views into one command list.
        bool const fenced = stage == PublicationStage::Fenced;
        Id const   recording = fenced ? event.payload[3] : event.related_id;
        for (std::size_t i = 0; i < count; ++i) {
            if (pending[i].recording_id == recording && recording) {
                pending[i].submission_id = fenced ? event.related_id : event.id;
                if (fenced) {
                    pending[i].fence_value = event.payload[2];
                }
            }
        }
        return;
    }
    PublicationOperation operation{.key = {event.payload[0], event.payload[1], event.payload[2], event.related_id},
                                   .frame_id = event.frame_id,
                                   .recording_id = event.frame_id ? event.parent_id : 0,
                                   .sample_begin = static_cast<std::uint32_t>(event.payload[3] >> 32),
                                   .sample_end = static_cast<std::uint32_t>(event.payload[3]),
                                   .gpu_status = event.gpu_status};
    if (stage == PublicationStage::Queued || stage == PublicationStage::Recorded) {
        if (count == pending.size()) {
            std::move(pending.begin() + 1, pending.end(), pending.begin());
            --count;
            ++evictions;
        }
        pending[count++] = operation;
        return;
    }
    for (std::size_t i = 0; i < count; ++i) {
        if (pending[i].key == operation.key && pending[i].frame_id == event.frame_id) {
            operation.submission_id = pending[i].submission_id;
            operation.fence_value = pending[i].fence_value;
            std::move(pending.begin() + i + 1, pending.begin() + count, pending.begin() + i);
            pending[--count] = {};
            break;
        }
    }
    if (stage == PublicationStage::Accepted) {
        last_accepted = operation;
    } else if (stage == PublicationStage::Retired && event.status == Status::Valid) {
        last_completed = operation;
    } else if (event.status == Status::Error) {
        last_failed = operation;
    }
}

std::string PublicationFailureRecord::report() const {
    auto result = std::format("\nPublications pending={} evictions={} event_staging_drops={}", count, evictions, staging_drops);
    auto append = [&](std::string_view label, PublicationOperation const& op) {
        if (op.key.request_id) {
            result += std::format(
                "\n{} world={} view={} revision={} request={} frame={} recording={} submission={} fence={} samples=[{},{}) gpu={}", label,
                op.key.world_id, op.key.view_id, op.key.source_revision, op.key.request_id, op.frame_id, op.recording_id, op.submission_id,
                op.fence_value, op.sample_begin, op.sample_end, status_name(op.gpu_status));
        }
    };
    append("Last accepted", last_accepted);
    append("Last completed", last_completed);
    append("Last failed", last_failed);
    for (std::size_t i = 0; i < count; ++i) {
        append("Pending", pending[i]);
    }
    return result;
}
bool record(Event event) noexcept {
    try {
        return recorder().publish(event);
    } catch (...) {
        return false;
    }
}
bool record(FrameSummary frame) noexcept {
    try {
        return recorder().publish(frame);
    } catch (...) {
        return false;
    }
}
void instant(std::string_view label, Category category, std::string_view detail, Id related_id) noexcept {
    auto event = make_event(EventKind::Instant, category, label, detail);
    event.related_id = related_id;
    record(event);
}
void counter(std::string_view label, double value, std::string_view unit, Category category, Id related_id, Status status) noexcept {
    auto event = make_event(EventKind::Counter, category, label);
    event.value = value;
    event.related_id = related_id;
    event.status = status;
    set_unit(event, unit);
    record(event);
}
void frame_mark(char const* name) noexcept {
#if defined(TAJS_TRACY_ENABLED)
    if (recorder().tracy_enabled()) {
        tracy::Profiler::SendFrameMark(name);
    }
#else
    static_cast<void>(name);
#endif
}
bool tracy_compiled() noexcept {
#if defined(TAJS_TRACY_ENABLED)
    return true;
#else
    return false;
#endif
}
bool tracy_connected() noexcept {
#if defined(TAJS_TRACY_ENABLED)
    return TracyIsStarted && TracyIsConnected;
#else
    return false;
#endif
}
std::uint64_t tracy_connection_generation() noexcept {
#if defined(TAJS_TRACY_ENABLED) && defined(TRACY_ON_DEMAND)
    return TracyIsStarted ? tracy::GetProfiler().ConnectionId() : 0;
#else
    return 0;
#endif
}
Scope::Scope(std::string_view label, Category category, Id related_id, EventKind kind, Recorder* destination) noexcept {
    try {
        destination_ = destination ? destination : &recorder();
        if (!destination_->scopes_enabled()) {
            destination_ = nullptr;
            return;
        }
        event_ = make_event(kind, category, label);
        event_.related_id = related_id;
        previous_parent_ = current_parent;
        current_parent = event_.id;
        auto pending = event_;
        pending.status = Status::Pending;
        destination_->publish(pending);
    } catch (...) {
        destination_ = nullptr;
    }
}
Scope::~Scope() {
    if (destination_) {
        event_.end = now();
        current_parent = previous_parent_;
        destination_->publish(event_);
    }
}
} // namespace tajs::diagnostics
