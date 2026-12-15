#pragma once

#include "engine/core/diagnostics/diagnostics.h"

#include <atomic>
#include <chrono>
#include <exception>
#include <functional>
#include <stdexcept>
#include <thread>
#include <utility>

namespace tajs::core {
// One producer and one dedicated consumer. A successful poll hands the
// consumer's result storage back to the producer, including on failure.
class FrameWorker {
public:
    explicit FrameWorker(std::string_view name, std::move_only_function<void() noexcept> wake = {})
        : thread_([this, name = std::string(name), wake = std::move(wake)]() mutable {
              diagnostics::name_thread(name);
              for (;;) {
                  state_.wait(State::Idle);
                  if (state_.load() == State::Stop)
                      return;
                  diagnostics::counter("Frame queue age", std::chrono::duration<double, std::milli>(Clock::now() - queued_).count(), "ms");
                  try {
                      work_();
                  } catch (...) {
                      error_ = std::current_exception();
                  }
                  work_ = {};
                  state_.store(State::Idle);
                  state_.notify_one();
                  // A window owner can now poll results, including exceptions.
                  if (wake)
                      wake();
              }
          }) {}
    ~FrameWorker() { stop(); }
    [[nodiscard]] bool busy() const noexcept { return state_.load() == State::Running; }
    bool poll() {
        if (busy())
            return false;
        if (error_)
            std::rethrow_exception(std::exchange(error_, {}));
        return true;
    }
    void submit(std::move_only_function<void()> work) {
        if (state_.load() == State::Stop) {
            throw std::logic_error("Frame worker has stopped.");
        }
        if (!poll())
            throw std::logic_error("Frame worker already has work.");
        work_ = std::move(work);
        queued_ = Clock::now();
        state_.store(State::Running);
        state_.notify_one();
    }

protected:
    // Window owners may need to service sent messages until the thread
    // actually exits. The jthread retains the handle and joins on destruction.
    std::jthread::native_handle_type stop() noexcept {
        state_.wait(State::Running);
        state_.store(State::Stop);
        state_.notify_one();
        return thread_.native_handle();
    }

private:
    using Clock = std::chrono::steady_clock;
    enum class State { Idle, Running, Stop };
    std::atomic<State>              state_{State::Idle};
    Clock::time_point               queued_;
    std::move_only_function<void()> work_;
    std::exception_ptr              error_;
    std::jthread                    thread_;
};
} // namespace tajs::core
