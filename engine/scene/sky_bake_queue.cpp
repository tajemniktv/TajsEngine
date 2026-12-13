#include "engine/scene/sky_bake_queue.h"

#include <utility>

namespace tajs::scene {
namespace {
bool same_source(SkyBakeRequest const& a, SkyBakeRequest const& b) {
    return a.texture == b.texture && a.environment_entity == b.environment_entity &&
           assets::procedural_sky_bake_key(a.parameters) == assets::procedural_sky_bake_key(b.parameters);
}

bool same_request(SkyBakeRequest const& a, SkyBakeRequest const& b) {
    return same_source(a, b) && a.world_to_environment == b.world_to_environment && a.yaw_degrees == b.yaw_degrees && a.sun == b.sun &&
           a.state == b.state && a.celestial == b.celestial;
}

auto bake(SkyBakeRequest const& request, std::stop_token stop) {
    return assets::procedural_sky_environment(request.parameters, request.sun, request.state, stop);
}
} // namespace

SkyBakeQueue::SkyBakeQueue(BakeImage baker) : bake_image_(baker ? std::move(baker) : bake) {}

SkyBakeQueue::~SkyBakeQueue() {
    // Drop queued work and signal an active integration before jthread joins.
    reset();
}

SkyBakePublication SkyBakeQueue::resolve(SkyBakeRequest request) {
    assets::validate_procedural_sky(request.parameters);
    std::unique_lock lock(mutex_);
    // While orientation or time changes, sample the previous HDR with its own
    // transform and light state. Never rotate it underneath the previous sun.
    auto current = [this] {
        auto const& state = published_->request;
        return SkyBakePublication{state.celestial, published_->encoded, state.world_to_environment, state.yaw_degrees};
    };
    if (!published_ || !same_source(published_->request, request)) {
        // A newly selected recipe has no compatible HDR to hold
        // while it bakes. Seed its first publication before accepting live edits.
        discard_pending(lock);
        published_.reset();
        lock.unlock();
        auto encoded = bake_image_(request, {});
        lock.lock();
        published_ = Published{.request = std::move(request), .encoded = std::move(encoded)};
        return current();
    }
    if (!same_request(published_->request, request)) {
        collect(request);
    }
    if (same_request(published_->request, request)) {
        // Undo or a scrub back to the displayed time supersedes outstanding bakes.
        discard_pending(lock);
        return current();
    }
    if (running_ && same_request(running_->request, request)) {
        if (pending_) {
            ++stats_.coalesced;
            pending_.reset();
        }
        return current();
    }
    if (pending_ && same_request(pending_->request, request)) {
        return current();
    }
    if (!worker_.joinable()) {
        worker_ = std::jthread([this](std::stop_token stop) { work(stop); });
    }
    if (pending_) {
        ++stats_.coalesced;
    }
    pending_ = Job{.request = std::move(request)};
    wake_.notify_one();
    return current();
}

void SkyBakeQueue::collect(SkyBakeRequest const& request) {
    if (!complete_) {
        return;
    }
    auto completed = std::exchange(complete_, std::nullopt);
    // A compatible intermediate time is useful while the sky is advancing.
    // Only the exact request may surface an error to the viewport.
    try {
        if (auto encoded = std::move(completed->result).take(stats_.last);
            encoded && completed->job.request.world_to_environment == request.world_to_environment &&
            completed->job.request.yaw_degrees == request.yaw_degrees) {
            published_ = Published{.request = std::move(completed->job.request), .encoded = std::move(*encoded)};
        }
    } catch (...) {
        if (same_request(completed->job.request, request)) {
            throw;
        }
    }
}

SkyBakeStats SkyBakeQueue::stats() const {
    std::lock_guard lock(mutex_);
    auto            result = stats_;
    result.queued_input_bytes = pending_ ? sizeof(SkyBakeRequest) : 0U;
    return result;
}

bool SkyBakeQueue::ready() const {
    std::lock_guard lock(mutex_);
    return complete_.has_value();
}

bool SkyBakeQueue::pending() const {
    std::lock_guard lock(mutex_);
    return pending_.has_value() || complete_.has_value() || running_.has_value();
}

void SkyBakeQueue::seed_from(SkyBakeQueue const& source) {
    if (&source == this) {
        return;
    }
    std::optional<Published> seed;
    {
        std::lock_guard source_lock(source.mutex_);
        seed = source.published_;
    }
    std::unique_lock lock(mutex_);
    discard_pending(lock);
    published_ = std::move(seed);
}

void SkyBakeQueue::reset() {
    std::unique_lock lock(mutex_);
    discard_pending(lock);
    published_.reset();
}

void SkyBakeQueue::discard_pending(std::unique_lock<std::mutex>& lock) {
    pending_.reset();
    complete_.reset();
    if (auto active = std::exchange(running_, std::nullopt)) {
        // Detach first. The worker may finish concurrently and stop callbacks
        // must never run under the queue lock.
        lock.unlock();
        active->work.cancel();
        lock.lock();
    }
}

void SkyBakeQueue::work(std::stop_token stop) {
    std::unique_lock lock(mutex_);
    while (wake_.wait(lock, stop, [this] { return pending_.has_value(); }) && !stop.stop_requested()) {
        running_ = std::exchange(pending_, std::nullopt);
        auto job = *running_;
        lock.unlock();
        auto result = job.work.run([&](std::stop_token token) { return bake_image_(job.request, token); });
        lock.lock();
        // Only this worker sets running_. A reset detaches the old job even
        // when a replacement has the very same sky and clock values.
        if (running_) {
            complete_ = Completed{std::move(job), std::move(result)};
            running_.reset();
        }
    }
}
} // namespace tajs::scene
