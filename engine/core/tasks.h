#pragma once
#include <cstdint>
#include <exception>
#include <functional>
#include <future>
#include <optional>
#include <stdexcept>
#include <type_traits>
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
    using Result = std::invoke_result_t<F>;
    std::promise<Result> promise;
    auto                 result = promise.get_future();
    std::optional<F>     callable(std::move(work));
    // Destroy captured inputs before waking anyone waiting on the future.
    if (!try_schedule(priority, [promise = std::move(promise), callable = std::move(callable)]() mutable noexcept {
            try {
                if constexpr (std::is_void_v<Result>) {
                    (*callable)();
                    callable.reset();
                    promise.set_value();
                } else if constexpr (std::is_lvalue_reference_v<Result>) {
                    Result value = (*callable)();
                    callable.reset();
                    promise.set_value(value);
                } else {
                    Result value = (*callable)();
                    callable.reset();
                    promise.set_value(std::move(value));
                }
            } catch (...) {
                callable.reset();
                promise.set_exception(std::current_exception());
            }
        })) {
        throw std::runtime_error("Engine task queue full");
    }
    return result;
}
}
