#pragma once

#include <windows.h>

#include <chrono>
#include <ratio>

namespace tajs::platform
    {
    inline DWORD wait_for_messages_or_event(HANDLE event, DWORD timeout = INFINITE)
        {
        return MsgWaitForMultipleObjectsEx(1, &event, timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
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
                if (timer_)
                    {
                    CloseHandle(timer_);
                    }
                }

            MessageTimer(const MessageTimer &)             = delete;
            MessageTimer & operator=(const MessageTimer &) = delete;

            void wait_until(Clock::time_point deadline) const
                {
                const auto remaining = deadline - Clock::now();
                if (remaining <= Clock::duration::zero())
                    {
                    return;
                    }

                using TimerTicks = std::chrono::duration <LONGLONG, std::ratio <1, 10'000'000>>;
                LARGE_INTEGER due{};
                due . QuadPart = -std::chrono::ceil <TimerTicks>(remaining) . count();
                if (timer_ && SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE) &&
                    wait_for_messages_or_event(timer_) != WAIT_FAILED)
                    {
                    return;
                    }

                const auto fallback = deadline - Clock::now();
                if (fallback > Clock::duration::zero())
                    {
                    const auto timeout = std::chrono::ceil <std::chrono::milliseconds>(fallback) . count();
                    MsgWaitForMultipleObjectsEx(0, nullptr, static_cast <DWORD>(timeout), QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                    }
                }

        private:
            HANDLE timer_ = nullptr;
        };
    } // namespace tajs::platform
