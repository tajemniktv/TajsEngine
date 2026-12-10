#pragma once

#include "engine/core/input_event.h"

#include <windows.h>
#include <string>
#include <string_view>

namespace tajs::platform {
enum class DragPreviewKind { Dock, Float, Asset, Unavailable };

// Hit-transparent feedback that remains visible while Win32 runs its window move loop.
class DragPreview {
public:
    DragPreview() = default;
    ~DragPreview();
    DragPreview(DragPreview const&) = delete;
    DragPreview& operator=(DragPreview const&) = delete;

    void follow(HWND owner, core::Point screen, std::wstring_view title, std::wstring_view action, DragPreviewKind kind);
    void target(HWND owner, core::Rect screen, std::wstring_view title = {});
    void hide();

private:
    [[nodiscard]] bool create(HWND owner);
    void update(std::wstring_view title, std::wstring_view action, DragPreviewKind kind, bool target);
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
    HWND            window_ = nullptr;
    std::wstring    title_, action_;
    DragPreviewKind kind_ = DragPreviewKind::Dock;
    bool            target_ = false;
};
} // namespace tajs::platform
