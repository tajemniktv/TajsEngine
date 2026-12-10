#include "engine/platform/drag_preview.h"

#include <algorithm>
#include <cmath>

namespace tajs::platform {
namespace {
constexpr wchar_t  window_class[] = L"TajsDragPreview";
constexpr COLORREF background = RGB(40, 41, 58);
constexpr BYTE     opacity_card = 247;
constexpr BYTE     opacity_target = 145;

COLORREF accent(DragPreviewKind kind) {
    switch (kind) {
        case DragPreviewKind::Dock:
            return RGB(202, 158, 230);
        case DragPreviewKind::Float:
            return RGB(166, 192, 248);
        case DragPreviewKind::Asset:
            return RGB(166, 214, 189);
        case DragPreviewKind::Unavailable:
            return RGB(239, 177, 154);
    }
    return RGB(230, 230, 230);
}

int scaled(int dip, UINT dpi) { return MulDiv(dip, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI); }
}

DragPreview::~DragPreview() {
    if (window_) {
        DestroyWindow(window_);
    }
}

bool DragPreview::create(HWND owner) {
    if (window_) {
        return true;
    }
    auto* const instance = GetModuleHandleW(nullptr);
    WNDCLASSW   description{};
    description.lpfnWndProc = procedure;
    description.hInstance = instance;
    description.lpszClassName = window_class;
    if (!RegisterClassW(&description) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }
    window_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, window_class, L"", WS_POPUP, 0, 0, 0,
                              0, owner, nullptr, instance, this);
    return window_ != nullptr;
}

void DragPreview::update(std::wstring_view title, std::wstring_view action, DragPreviewKind kind, bool target) {
    if (title != title_ || action != action_ || kind != kind_ || target != target_) {
        title_ = title;
        action_ = action;
        kind_ = kind;
        target_ = target;
        SetWindowTextW(window_, action_.empty() ? title_.c_str() : (title_ + L" — " + action_).c_str());
        InvalidateRect(window_, nullptr, FALSE);
    }
    SetLayeredWindowAttributes(window_, 0, target ? opacity_target : opacity_card, LWA_ALPHA);
}

void DragPreview::follow(HWND owner, core::Point screen, std::wstring_view title, std::wstring_view action, DragPreviewKind kind) {
    POINT const cursor{std::lround(screen.x), std::lround(screen.y)};
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    if (!GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST), &monitor) || !create(owner)) {
        hide();
        return;
    }
    update(title, action, kind, false);
    auto const place = [&](UINT dpi) {
        auto const& work = monitor.rcWork;
        auto const  width = std::min<LONG>(scaled(236, dpi), work.right - work.left);
        auto const  height = std::min<LONG>(scaled(50, dpi), work.bottom - work.top);
        auto        x = cursor.x + scaled(18, dpi);
        auto        y = cursor.y + scaled(21, dpi);
        if (x + width > work.right) {
            x = cursor.x - width - scaled(14, dpi);
        }
        if (y + height > work.bottom) {
            y = cursor.y - height - scaled(12, dpi);
        }
        SetWindowPos(window_, HWND_TOPMOST, std::clamp(x, work.left, work.right - width), std::clamp(y, work.top, work.bottom - height),
                     width, height, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    };
    auto const dpi = GetDpiForWindow(window_);
    place(dpi);
    // The first position puts the popup on the pointer's monitor even if its old DPI differs.
    if (auto const moved_dpi = GetDpiForWindow(window_); moved_dpi != dpi && moved_dpi != 0) {
        place(moved_dpi);
    }
    UpdateWindow(window_);
}

void DragPreview::target(HWND owner, core::Rect screen, std::wstring_view title) {
    if (screen.empty() || !create(owner)) {
        hide();
        return;
    }
    update(title, {}, DragPreviewKind::Dock, true);
    SetWindowPos(window_, HWND_TOPMOST, std::lround(screen.x), std::lround(screen.y), std::lround(screen.width), std::lround(screen.height),
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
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
    auto* const preview = reinterpret_cast<DragPreview*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCDESTROY && preview) {
        preview->window_ = nullptr;
    }
    if (message == WM_DPICHANGED) {
        InvalidateRect(window, nullptr, FALSE);
        return 0;
    }
    if (message == WM_PAINT && preview) {
        PAINTSTRUCT paint{};
        auto* const dc = BeginPaint(window, &paint);
        RECT        area{};
        GetClientRect(window, &area);
        auto* const brush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
        auto const  dpi = GetDpiForWindow(window);
        auto const  color = accent(preview->kind_);
        auto const  border = scaled(2, dpi);
        SetDCBrushColor(dc, color);
        FillRect(dc, &area, brush);
        InflateRect(&area, -border, -border);
        SetDCBrushColor(dc, preview->target_ ? RGB(95, 74, 128) : background);
        FillRect(dc, &area, brush);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(246, 232, 255));
        LOGFONTW font{};
        font.lfHeight = -scaled(14, dpi);
        wcscpy_s(font.lfFaceName, L"Segoe UI");
        auto* const text_font = CreateFontIndirectW(&font);
        auto* const previous = SelectObject(dc, text_font ? text_font : GetStockObject(DEFAULT_GUI_FONT));
        InflateRect(&area, -scaled(10, dpi), 0);
        constexpr UINT format = DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX;
        if (preview->target_) {
            DrawTextW(dc, preview->title_.c_str(), -1, &area, format | DT_CENTER);
        } else {
            auto title = area;
            title.bottom = area.top + scaled(23, dpi);
            DrawTextW(dc, preview->title_.c_str(), -1, &title, format);
            area.top = title.bottom;
            SetTextColor(dc, color);
            DrawTextW(dc, preview->action_.c_str(), -1, &area, format);
        }
        SelectObject(dc, previous);
        if (text_font) {
            DeleteObject(text_font);
        }
        EndPaint(window, &paint);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}
} // namespace tajs::platform
