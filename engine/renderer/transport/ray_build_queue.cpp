#include "engine/renderer/transport/ray_build_queue.h"

#include "engine/renderer/transport/ray_acceleration.h"

#include <chrono>
#include <exception>
#include <stdexcept>
#include <utility>

namespace tajs::renderer {
bool RayBuildQueue::Ticket::ready() const { return result.wait_for(std::chrono::seconds::zero()) == std::future_status::ready; }

RayBuildQueue::RayBuildQueue() {
    for (auto& worker : workers_) {
        worker = std::jthread([this](std::stop_token stop) { run(stop); });
    }
}

RayBuildQueue::~RayBuildQueue() {
    for (auto& worker : workers_) {
        worker.request_stop();
    }
}

std::shared_ptr<RayBuildQueue::Ticket> RayBuildQueue::submit(std::shared_ptr<assets::MeshAsset const> source,
                                                             scene::RayBuildMethod                    method) {
    if (!source || source->deformation_active || source->topology != assets::MeshTopology::Triangles) {
        throw std::invalid_argument("Background ray builds require a rigid triangle mesh.");
    }
    auto const       bytes = std::span(source->vertices).size_bytes() + std::span(source->indices).size_bytes();
    std::unique_lock lock(mutex_);
    // Permit a single large source to make progress. Count active work too.
    if (sources_ >= max_sources || (sources_ && (bytes_ >= max_input_bytes || bytes > max_input_bytes - bytes_))) {
        return {};
    }
    std::promise<Result> completion;
    auto                 ticket = std::make_shared<Ticket>(Ticket{std::move(source), method, completion.get_future()});
    pending_.push_back({ticket, std::move(completion), bytes});
    ++sources_;
    bytes_ += bytes;
    lock.unlock();
    wake_.notify_one();
    return ticket;
}

void RayBuildQueue::run(std::stop_token stop) {
    std::unique_lock lock(mutex_);
    while (wake_.wait(lock, stop, [this] { return !pending_.empty(); }) && !stop.stop_requested()) {
        auto job = std::move(pending_.front());
        pending_.pop_front();
        lock.unlock();
        if (auto ticket = job.ticket.lock()) {
            try {
                auto const& mesh = *ticket->source;
                job.completion.set_value(build_ray_blas(mesh.vertices, mesh.indices, {}, ticket->method));
            } catch (...) {
                job.completion.set_exception(std::current_exception());
            }
        }
        lock.lock();
        --sources_;
        bytes_ -= job.bytes;
    }
}
} // namespace tajs::renderer
