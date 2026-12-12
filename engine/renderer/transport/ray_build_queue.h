#pragma once

#include "engine/scene/ray_settings.h"

#include <array>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <future>
#include <memory>
#include <mutex>
#include <thread>

namespace tajs::assets {
struct MeshAsset;
}

namespace tajs::renderer {
class RayBlas;

// Workers receive immutable CPU data only. Views share a ticket through the
// render mesh for this exact source and builder. Dropping it cancels queued work.
class RayBuildQueue {
public:
    using Result = std::shared_ptr<RayBlas const>;
    struct Ticket {
        std::shared_ptr<assets::MeshAsset const> source;
        scene::RayBuildMethod                    method;
        std::future<Result>                      result;
        [[nodiscard]] bool ready() const;
    };

    RayBuildQueue();
    ~RayBuildQueue();
    // A null result applies backpressure. Retry on the next presentation tick.
    [[nodiscard]] std::shared_ptr<Ticket> submit(std::shared_ptr<assets::MeshAsset const> source, scene::RayBuildMethod method);
    static constexpr std::size_t max_sources = 256;
    static constexpr std::size_t max_input_bytes = 16U * 1024U * 1024U;

private:
    struct Pending {
        std::weak_ptr<Ticket> ticket;
        std::promise<Result>  completion;
        std::size_t           bytes;
    };
    void run(std::stop_token stop);

    std::mutex                  mutex_;
    std::condition_variable_any wake_;
    std::deque<Pending>         pending_;
    std::size_t                 sources_ = 0;
    std::size_t                 bytes_ = 0;
    // Join before releasing the waiting queue and the synchronization objects.
    std::array<std::jthread, 2> workers_;
};
} // namespace tajs::renderer
