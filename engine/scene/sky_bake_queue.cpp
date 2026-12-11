#include "engine/scene/sky_bake_queue.h"

#include <utility>

namespace tajs::scene {
namespace {
bool same_source(SkyBakeRequest const& a, SkyBakeRequest const& b) {
    return a.texture == b.texture && a.environment_entity == b.environment_entity &&
           assets::procedural_sky_bake_key(a.parameters) == assets::procedural_sky_bake_key(b.parameters) &&
           a.world_to_environment == b.world_to_environment && a.yaw_degrees == b.yaw_degrees;
}

bool same_request(SkyBakeRequest const& a, SkyBakeRequest const& b) {
    return same_source(a, b) && a.sun == b.sun && a.state == b.state && a.celestial == b.celestial;
}

auto bake(SkyBakeRequest const& request) { return assets::procedural_sky_environment(request.parameters, request.sun, request.state); }
} // namespace

SkyBakeQueue::SkyBakeQueue(BakeImage baker) : bake_image_(baker ? std::move(baker) : bake) {}

SkyBakePublication SkyBakeQueue::resolve(SkyBakeRequest request) {
    assets::validate_procedural_sky(request.parameters);
    std::unique_lock lock(mutex_);
    if (!published_ || !same_source(published_->job.request, request)) {
        // A newly selected recipe/orientation has no compatible HDR to hold
        // while it bakes. Seed its first publication before accepting live edits.
        discard_pending();
        published_.reset();
        lock.unlock();
        auto encoded = bake_image_(request);
        lock.lock();
        published_ = Completed{.job = {++serial_, std::move(request)}, .encoded = std::move(encoded)};
        return {published_->job.request.celestial, published_->encoded};
    }
    if (!same_request(published_->job.request, request)) {
        collect(request);
    }
    if (same_request(published_->job.request, request)) {
        // Undo or a scrub back to the displayed time supersedes outstanding bakes.
        discard_pending();
        return {published_->job.request.celestial, published_->encoded};
    }
    if (running_ && running_->serial > discard_through_ && same_request(running_->request, request)) {
        pending_.reset();
        return {published_->job.request.celestial, published_->encoded};
    }
    if (pending_ && same_request(pending_->request, request)) {
        return {published_->job.request.celestial, published_->encoded};
    }
    pending_ = Job{++serial_, std::move(request)};
    if (!worker_.joinable()) {
        worker_ = std::jthread([this](std::stop_token stop) { work(stop); });
    }
    wake_.notify_one();
    return {published_->job.request.celestial, published_->encoded};
}

void SkyBakeQueue::collect(SkyBakeRequest const& request) {
    if (!complete_) {
        return;
    }
    auto completed = std::exchange(complete_, std::nullopt);
    if (completed->error && same_request(completed->job.request, request)) {
        std::rethrow_exception(completed->error);
    }
    if (!completed->error) {
        published_ = std::move(completed);
    }
}

bool SkyBakeQueue::ready() const {
    std::lock_guard lock(mutex_);
    return complete_.has_value();
}

bool SkyBakeQueue::pending() const {
    std::lock_guard lock(mutex_);
    return pending_.has_value() || complete_.has_value() || (running_ && running_->serial > discard_through_);
}

void SkyBakeQueue::seed_from(SkyBakeQueue const& source) {
    if (&source == this) {
        return;
    }
    std::scoped_lock lock(mutex_, source.mutex_);
    discard_pending();
    published_ = source.published_;
}

void SkyBakeQueue::reset() {
    std::lock_guard lock(mutex_);
    discard_pending();
    published_.reset();
}

void SkyBakeQueue::discard_pending() {
    discard_through_ = serial_;
    pending_.reset();
    complete_.reset();
}

void SkyBakeQueue::work(std::stop_token stop) {
    std::unique_lock lock(mutex_);
    while (wake_.wait(lock, stop, [this] { return pending_.has_value(); }) && !stop.stop_requested()) {
        running_ = std::exchange(pending_, std::nullopt);
        Completed result{.job = *running_, .encoded = {}};
        lock.unlock();
        try {
            result.encoded = bake_image_(result.job.request);
        } catch (...) {
            result.error = std::current_exception();
        }
        lock.lock();
        if (result.job.serial > discard_through_) {
            complete_ = std::move(result);
        }
        running_.reset();
    }
}
} // namespace tajs::scene
