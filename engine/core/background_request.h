#pragma once

#include <chrono>
#include <cstddef>
#include <exception>
#include <functional>
#include <optional>
#include <stop_token>
#include <type_traits>
#include <utility>

namespace tajs::core {
enum class BackgroundOutcome { Pending, Accepted, Canceled, Failed };

struct BackgroundTiming {
    // Bytes in the queued input itself. Excludes referenced, already-owned snapshots and worker scratch.
    std::size_t              input_bytes = 0;
    std::chrono::nanoseconds wait{}, execution{}, completion_age{};
    BackgroundOutcome        outcome = BackgroundOutcome::Pending;
};

// Each request has one consuming owner. A worker owns no publication state.
// Invalidation still wins after completion, including over a late exception.
template <typename T> class BackgroundCompletion {
public:
    [[nodiscard]] std::optional<T> take(BackgroundTiming& timing) && {
        timing = timing_;
        timing.completion_age = Clock::now() - finished_;
        if (stop_.stop_requested()) {
            timing.outcome = BackgroundOutcome::Canceled;
            return std::nullopt;
        }
        if (failure_) {
            timing.outcome = BackgroundOutcome::Failed;
            std::rethrow_exception(failure_);
        }
        timing.outcome = BackgroundOutcome::Accepted;
        return std::move(value_);
    }

private:
    friend class BackgroundRequest;
    using Clock = std::chrono::steady_clock;
    BackgroundTiming   timing_;
    Clock::time_point  finished_;
    std::stop_token    stop_;
    std::optional<T>   value_;
    std::exception_ptr failure_;
};

// Copy into an executor after the owner has admitted the input. All copies
// share cancellation. The owner chooses snapshot compatibility and queue depth.
class BackgroundRequest {
public:
    explicit BackgroundRequest(std::size_t input_bytes) : input_bytes_(input_bytes) {}
    void cancel() { stop_.request_stop(); }
    [[nodiscard]] bool canceled() const { return stop_.stop_requested(); }

    template <typename Work> [[nodiscard]] auto run(Work&& work) const {
        BackgroundCompletion<std::invoke_result_t<Work, std::stop_token>> result;
        result.stop_ = stop_.get_token();
        result.timing_.input_bytes = input_bytes_;
        auto const started = Clock::now();
        result.timing_.wait = started - queued_;
        try {
            if (!canceled()) {
                result.value_.emplace(std::invoke(std::forward<Work>(work), stop_.get_token()));
            }
        } catch (...) {
            result.failure_ = std::current_exception();
        }
        result.finished_ = Clock::now();
        result.timing_.execution = result.finished_ - started;
        return result;
    }

private:
    using Clock = std::chrono::steady_clock;
    std::stop_source  stop_;
    std::size_t       input_bytes_;
    Clock::time_point queued_ = Clock::now();
};
} // namespace tajs::core
