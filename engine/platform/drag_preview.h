#pragma once

#include "engine/core/input_event.h"

#include <windows.h>
#include <string>

namespace tajs::platform {
// A hit-transparent preview that can be positioned while Win32 runs its window move loop.
class DragPreview {
public:
    DragPreview() = default;
    ~DragPreview();
    DragPreview(DragPreview const&) = delete;
    DragPreview& operator=(DragPreview const&) = delete;

    void show(HWND owner, core::Rect screen, std::wstring label, bool dock);
    void hide();

private:
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
    HWND         window_ = nullptr;
    std::wstring label_;
    bool         dock_ = false;
};
} // namespace tajs::platform
