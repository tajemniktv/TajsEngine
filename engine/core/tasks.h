#pragma once
#include <future>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <utility>

namespace tajs::core {
enum class Priority { Simulation, Interactive, Background };
struct TaskStats {
    std::uint64_t outstanding, active, completed, rejected;
    unsigned      workers, reserved, waiting_simulation, waiting_interactive, waiting_background;
};
[[nodiscard]] bool on_task_worker() noexcept;
[[nodiscard]] unsigned worker_count() noexcept;
[[nodiscard]] Priority current_priority() noexcept;
[[nodiscard]] TaskStats task_stats() noexcept;
// Final shutdown by the host after all producers stop, before tearing down
// diagnostics and process-wide resources. Never call from an engine worker.
void drain_tasks() noexcept;
struct HostTasks {
    ~HostTasks() { drain_tasks(); }
};
// May reject under pressure. No submission executes on an external caller.
// Captures must own inputs until completion. Dropping a future never joins.
[[nodiscard]] bool try_schedule(Priority priority, std::move_only_function<void() noexcept> work);
void parallel_invoke(unsigned count, std::function<void()> const& work);

template <class F> auto async(Priority priority, F work) {
    std::packaged_task<std::invoke_result_t<F>()> task(std::move(work));
    auto                                          result = task.get_future();
    if (!try_schedule(priority, [task = std::move(task)]() mutable noexcept { task(); })) {
        throw std::runtime_error("Engine task queue full");
    }
    return result;
}
}
