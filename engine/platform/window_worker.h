#pragma once

#include "engine/core/frame_worker.h"

#include <windows.h>

namespace tajs::platform {
// DXGI may send synchronous messages to the HWND during Present/resize.
// Service sent messages even on exceptional teardown, without dispatching
// new posted input or consuming WM_QUIT.
class WindowWorker final : public core::FrameWorker {
public:
    using FrameWorker::FrameWorker;
    ~WindowWorker() {
        drain();
        // Idle only means the frame returned. Thread-local cleanup can
        // still synchronously call the owner before the final join.
        HANDLE const thread = stop();
        while (MsgWaitForMultipleObjectsEx(1, &thread, INFINITE, QS_SENDMESSAGE, MWMO_INPUTAVAILABLE) == WAIT_OBJECT_0 + 1) {
            MSG message{};
            PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
        }
    }
    void drain() const noexcept {
        while (busy()) {
            MSG message{};
            PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
            MsgWaitForMultipleObjectsEx(0, nullptr, 1, QS_SENDMESSAGE, MWMO_INPUTAVAILABLE);
        }
    }
};
} // namespace tajs::platform
