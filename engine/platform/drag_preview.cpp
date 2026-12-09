#include "engine/platform/drag_preview.h"

#include <cmath>
#include <utility>

namespace tajs::platform {
namespace {
constexpr wchar_t  window_class[] = L"TajsDragPreview";
constexpr COLORREF accent = RGB(202, 158, 230);
constexpr COLORREF background = RGB(40, 41, 58);
}

DragPreview::~DragPreview() {
    if (window_) {
        DestroyWindow(window_);
    }
}

void DragPreview::show(HWND owner, core::Rect screen, std::wstring label, bool dock) {
    if (screen.empty()) {
        hide();
        return;
    }
    if (!window_) {
        auto* const instance = GetModuleHandleW(nullptr);
        WNDCLASSW   description{};
        description.lpfnWndProc = procedure;
        description.hInstance = instance;
        description.lpszClassName = window_class;
        if (!RegisterClassW(&description) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            return;
        }
        window_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, window_class, L"", WS_POPUP, 0,
                                  0, 0, 0, owner, nullptr, instance, this);
        if (!window_) {
            return;
        }
    }
    bool const repaint = dock != dock_ || label != label_;
    dock_ = dock;
    label_ = std::move(label);
    SetLayeredWindowAttributes(window_, 0, dock ? 145 : 237, LWA_ALPHA);
    SetWindowPos(window_, HWND_TOPMOST, std::lround(screen.x), std::lround(screen.y), std::lround(screen.width), std::lround(screen.height),
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
    if (repaint) {
        InvalidateRect(window_, nullptr, FALSE);
    }
    UpdateWindow(window_);
}

void DragPreview::hide() {
    if (window_) {
        ShowWindow(window_, SW_HIDE);
    }
}

LRESULT CALLBACK DragPreview::procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE) {
        auto const* create = reinterpret_cast<CREATESTRUCTW const*>(lparam);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    if (message == WM_NCHITTEST) {
        return HTTRANSPARENT;
    }
    if (message == WM_MOUSEACTIVATE) {
        return MA_NOACTIVATE;
    }
    auto const* preview = reinterpret_cast<DragPreview const*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_PAINT && preview) {
        PAINTSTRUCT paint{};
        auto* const dc = BeginPaint(window, &paint);
        RECT        area{};
        GetClientRect(window, &area);
        auto* const brush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
        SetDCBrushColor(dc, accent);
        FillRect(dc, &area, brush);
        InflateRect(&area, -2, -2);
        SetDCBrushColor(dc, preview->dock_ ? RGB(95, 74, 128) : background);
        FillRect(dc, &area, brush);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(246, 232, 255));
        SelectObject(dc, GetStockObject(DEFAULT_GUI_FONT));
        InflateRect(&area, -10, 0);
        DrawTextW(dc, preview->label_.c_str(), -1, &area, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        EndPaint(window, &paint);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}
} // namespace tajs::platform
