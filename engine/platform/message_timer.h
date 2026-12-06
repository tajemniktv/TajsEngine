#pragma once

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <ratio>
#include <system_error>

namespace tajs::platform
    {
    inline DWORD wait_for_messages_or_event(HANDLE event, DWORD const timeout = INFINITE)
        {
        return MsgWaitForMultipleObjectsEx(1U, &event, timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        }

    inline void wait_for_window_messages(DWORD const timeout)
        {
        if (MsgWaitForMultipleObjectsEx(0U, nullptr, timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE) == WAIT_FAILED)
            {
            throw std::system_error(static_cast <int>(GetLastError()), std::system_category(), "Could not wait for viewer window messages");
            }
        }

    // Wait for a steady-clock deadline or for window messages, whichever comes first.
    class MessageTimer
        {
        public:
            using Clock = std::chrono::steady_clock;

            MessageTimer() : timer_(
                                    CreateWaitableTimerExW(
                                                           nullptr,
                                                           nullptr,
                                                           CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                                           TIMER_MODIFY_STATE | SYNCHRONIZE
                                                          )
                                   ) {}

            ~MessageTimer()
                {
                if (timer_ != nullptr)
                    {
                    static_cast <void>(CloseHandle(timer_));
                    }
                }

            MessageTimer(MessageTimer const &)             = delete;
            MessageTimer & operator=(MessageTimer const &) = delete;

            void wait_until(Clock::time_point const deadline) const
                {
                auto const remaining = deadline - Clock::now();
                if (remaining <= Clock::duration::zero())
                    {
                    return;
                    }

                using TimerTicks = std::chrono::duration <LONGLONG, std::ratio <1, 10'000'000>>;
                LARGE_INTEGER const due{.QuadPart = -std::chrono::ceil <TimerTicks>(remaining) . count()};
                if (timer_ != nullptr && SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE) != FALSE &&
                    wait_for_messages_or_event(timer_) != WAIT_FAILED)
                    {
                    return;
                    }

                if (auto const fallback = deadline - Clock::now(); fallback > Clock::duration::zero())
                    {
                    auto const timeout = std::chrono::ceil <std::chrono::milliseconds>(fallback);
                    constexpr std::chrono::milliseconds maximum{INFINITE - 1UL};
                    wait_for_window_messages(static_cast <DWORD>(std::min(timeout, maximum) . count()));
                    }
                }

        private:
            HANDLE timer_ = nullptr;
        };
    } // namespace tajs::platform
