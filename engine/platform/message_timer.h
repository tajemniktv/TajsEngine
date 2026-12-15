#pragma once

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <ratio>
#include <system_error>

namespace tajs::platform {
inline DWORD wait_for_messages_or_event(HANDLE event, DWORD const timeout = INFINITE) {
    return MsgWaitForMultipleObjectsEx(1U, &event, timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
}

inline void wait_for_window_messages(DWORD const timeout) {
    if (MsgWaitForMultipleObjectsEx(0U, nullptr, timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE) == WAIT_FAILED) {
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "Could not wait for viewer window messages");
    }
}

// Wait for a steady-clock deadline or for window messages, whichever comes first.
class MessageTimer {
public:
    using Clock = std::chrono::steady_clock;

    MessageTimer()
        : timer_(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_MODIFY_STATE | SYNCHRONIZE)) {}

    ~MessageTimer() {
        if (timer_ != nullptr) {
            static_cast<void>(CloseHandle(timer_));
        }
    }

    MessageTimer(MessageTimer const&) = delete;
    MessageTimer& operator=(MessageTimer const&) = delete;

    // True only when the caller's event was consumed. This distinction
    // matters for DXGI frame latency handles, which reset when acquired.
    bool wait_until(Clock::time_point const deadline, HANDLE event = nullptr) const {
        auto const remaining = deadline - Clock::now();
        if (remaining <= Clock::duration::zero()) {
            return false;
        }

        using TimerTicks = std::chrono::duration<LONGLONG, std::ratio<1, 10'000'000>>;
        LARGE_INTEGER const due{.QuadPart = -std::chrono::ceil<TimerTicks>(remaining).count()};
        HANDLE              handles[2]{};
        DWORD               count = 0;
        if (event)
            handles[count++] = event;
        DWORD timeout_ms = INFINITE;
        if (timer_ != nullptr && SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE) != FALSE) {
            handles[count++] = timer_;
        } else {
            auto const                          fallback = std::max(deadline - Clock::now(), Clock::duration::zero());
            auto const                          timeout = std::chrono::ceil<std::chrono::milliseconds>(fallback);
            constexpr std::chrono::milliseconds maximum{INFINITE - 1UL};
            timeout_ms = static_cast<DWORD>(std::min(timeout, maximum).count());
        }
        DWORD const result = MsgWaitForMultipleObjectsEx(count, handles, timeout_ms, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (result == WAIT_FAILED)
            throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "Wait for messages or completion");
        return event && result == WAIT_OBJECT_0;
    }

private:
    HANDLE timer_ = nullptr;
};
} // namespace tajs::platform
