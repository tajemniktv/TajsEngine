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
    ~WindowWorker() { drain(); }
    void drain() const noexcept {
        while (busy()) {
            MSG message{};
            PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
            MsgWaitForMultipleObjectsEx(0, nullptr, 1, QS_SENDMESSAGE, MWMO_INPUTAVAILABLE);
        }
    }
};
} // namespace tajs::platform
