#pragma once

#include "engine/core/frame_worker.h"

#include <windows.h>
#include <system_error>

namespace tajs::platform {
// DXGI may send synchronous messages to the HWND during Present/resize.
// Service sent messages even on exceptional teardown, without dispatching
// new posted input or consuming WM_QUIT.
class WindowWorker final : public core::FrameWorker {
public:
    explicit WindowWorker(std::string_view name)
        : FrameWorker(name, [this]() noexcept { SetEvent(completion_); }), completion_(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {
        if (!completion_)
            throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "Create window worker completion event");
    }

    // Single-consumer wake hint. A prior completion may still be signaled
    // if the owner observed idle without waiting. Always recheck poll().
    [[nodiscard]] HANDLE completion_event() const noexcept { return completion_; }
    ~WindowWorker() {
        drain();
        // Idle only means the frame returned. Thread-local cleanup can
        // still synchronously call the owner before the final join.
        HANDLE const thread = stop();
        while (MsgWaitForMultipleObjectsEx(1, &thread, INFINITE, QS_SENDMESSAGE, MWMO_INPUTAVAILABLE) == WAIT_OBJECT_0 + 1) {
            MSG message{};
            PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
        }
        CloseHandle(completion_);
    }
    void drain() const noexcept {
        while (busy()) {
            MSG message{};
            PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
            MsgWaitForMultipleObjectsEx(1, &completion_, INFINITE, QS_SENDMESSAGE, MWMO_INPUTAVAILABLE);
        }
    }

private:
    HANDLE completion_;
};
} // namespace tajs::platform
