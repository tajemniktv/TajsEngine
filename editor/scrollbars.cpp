#include "editor/scrollbars.h"

#include "editor/editor_theme.h"

#include <oleacc.h>

#include <algorithm>

namespace tajs::editor::theme {
namespace {
constexpr UINT_PTR tracking_timer = 0x54415342;

struct Scrollbar {
    RECT area{};
    int line_button = 0;
    int thumb_start = 0;
    int thumb_end = 0;
    DWORD state[CCHILDREN_SCROLLBAR + 1]{};
};

bool read_bar(HWND window, LONG id, const RECT &window_rect, Scrollbar &bar) {
    SCROLLBARINFO info{.cbSize = sizeof(info)};
    if (!GetScrollBarInfo(window, id, &info) ||
        (info.rgstate[0] & (STATE_SYSTEM_INVISIBLE | STATE_SYSTEM_OFFSCREEN)) || IsRectEmpty(&info.rcScrollBar)) {
        return false;
    }
    bar.area = info.rcScrollBar;
    OffsetRect(&bar.area, -window_rect.left, -window_rect.top);
    const int length = id == OBJID_VSCROLL ? bar.area.bottom - bar.area.top : bar.area.right - bar.area.left;
    bar.line_button = std::clamp(info.dxyLineButton, 0, length / 2);
    bar.thumb_start = std::clamp(info.xyThumbTop, bar.line_button, length - bar.line_button);
    bar.thumb_end = std::clamp(info.xyThumbBottom, bar.thumb_start, length - bar.line_button);
    std::ranges::copy(info.rgstate, bar.state);
    return true;
}

RECT segment(const RECT &area, bool vertical, int from, int to) {
    if (vertical) {
        return {area.left, area.top + from, area.right, area.top + to};
    }
    return {area.left + from, area.top, area.left + to, area.bottom};
}

void draw_arrow(HDC dc, const RECT &area, bool vertical, int direction, const POINT &cursor, DWORD state) {
    if (IsRectEmpty(&area)) {
        return;
    }
    const bool enabled = !(state & (STATE_SYSTEM_UNAVAILABLE | STATE_SYSTEM_INVISIBLE));
    const bool hovered = enabled && PtInRect(&area, cursor);
    if (hovered) {
        rounded(dc, area, (state & STATE_SYSTEM_PRESSED) ? selected : field, 6);
    }
    const LONG x = (area.left + area.right) / 2;
    const LONG y = (area.top + area.bottom) / 2;
    const LONG offset = 2 * direction;
    POINT caret[3];
    if (vertical) {
        caret[0] = {x - 3, y - offset};
        caret[1] = {x, y + offset};
        caret[2] = {x + 3, y - offset};
    } else {
        caret[0] = {x - offset, y - 3};
        caret[1] = {x + offset, y};
        caret[2] = {x - offset, y + 3};
    }
    const auto pen = SelectObject(dc, GetStockObject(DC_PEN));
    SetDCPenColor(dc, enabled ? (hovered ? text : muted) : border);
    Polyline(dc, caret, 3);
    SelectObject(dc, pen);
}

void draw_bar(HDC dc, const Scrollbar &bar, bool vertical, POINT cursor) {
    const auto &area = bar.area;
    const int length = vertical ? area.bottom - area.top : area.right - area.left;
    const int width = vertical ? area.right - area.left : area.bottom - area.top;
    fill(dc, area, canvas);
    if (bar.thumb_end > bar.thumb_start && !(bar.state[3] & (STATE_SYSTEM_INVISIBLE | STATE_SYSTEM_UNAVAILABLE))) {
        auto thumb = segment(area, vertical, bar.thumb_start, bar.thumb_end);
        const bool hovered = PtInRect(&thumb, cursor);
        const LONG margin = std::max(1, width / 4);
        InflateRect(&thumb, vertical ? -margin : 0, vertical ? 0 : -margin);
        rounded(dc, thumb, (bar.state[3] & STATE_SYSTEM_PRESSED) ? accent : hovered ? muted : selected, 8);
    }
    draw_arrow(dc, segment(area, vertical, 0, bar.line_button), vertical, -1, cursor, bar.state[1]);
    draw_arrow(dc, segment(area, vertical, length - bar.line_button, length), vertical, 1, cursor, bar.state[5]);
}

void paint_bars(HWND window, HDC print_dc = nullptr) {
    RECT window_rect{};
    if ((!print_dc && !IsWindowVisible(window)) || !GetWindowRect(window, &window_rect)) {
        return;
    }
    Scrollbar vertical, horizontal;
    const auto style = GetWindowLongPtrW(window, GWL_STYLE);
    const bool show_vertical = (style & WS_VSCROLL) && read_bar(window, OBJID_VSCROLL, window_rect, vertical);
    const bool show_horizontal = (style & WS_HSCROLL) && read_bar(window, OBJID_HSCROLL, window_rect, horizontal);
    if (!show_vertical && !show_horizontal) {
        return;
    }
    const auto dc = print_dc ? print_dc : GetWindowDC(window);
    if (!dc) {
        return;
    }
    const int saved = SaveDC(dc);
    if (saved != 0) {
        POINT cursor{};
        GetCursorPos(&cursor);
        cursor.x -= window_rect.left;
        cursor.y -= window_rect.top;
        if (show_vertical) {
            draw_bar(dc, vertical, true, cursor);
        }
        if (show_horizontal) {
            draw_bar(dc, horizontal, false, cursor);
        }
        if (show_vertical && show_horizontal) {
            fill(dc, {vertical.area.left, horizontal.area.top, vertical.area.right, horizontal.area.bottom}, canvas);
        }
        RestoreDC(dc, saved);
    }
    if (!print_dc) {
        ReleaseDC(window, dc);
    }
}

LRESULT CALLBACK scrollbar_message(HWND window, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR) {
    if (message == WM_NCDESTROY) {
        KillTimer(window, tracking_timer);
        RemoveWindowSubclass(window, scrollbar_message, id);
        return DefSubclassProc(window, message, wparam, lparam);
    }
    if (message == WM_TIMER && wparam == tracking_timer) {
        paint_bars(window);
        return 0;
    }
    if ((message == WM_NCLBUTTONDOWN || message == WM_NCLBUTTONDBLCLK) && (wparam == HTVSCROLL || wparam == HTHSCROLL)) {
        // USER tracks a native drag in a modal loop and paints the moving thumb itself.
        SetTimer(window, tracking_timer, 16, nullptr);
        const auto result = DefSubclassProc(window, message, wparam, lparam);
        KillTimer(window, tracking_timer);
        paint_bars(window);
        return result;
    }
    // Let the native control process the scroll or layout change before reading its thumb geometry.
    const auto result = DefSubclassProc(window, message, wparam, lparam);
    switch (message) {
        case WM_NCMOUSEMOVE: {
            TRACKMOUSEEVENT tracking{sizeof(tracking), TME_NONCLIENT | TME_LEAVE, window, 0};
            TrackMouseEvent(&tracking);
            paint_bars(window);
            break;
        }
        case WM_NCPAINT:
        case WM_NCACTIVATE:
        case WM_NCMOUSELEAVE:
        case WM_CAPTURECHANGED:
        case WM_CANCELMODE:
        case WM_PAINT:
        case WM_SIZE:
        case WM_SHOWWINDOW:
        case WM_VSCROLL:
        case WM_HSCROLL:
        case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL:
        case WM_KEYDOWN:
        case LB_SETTOPINDEX:
        case LB_SETCURSEL:
        case LB_RESETCONTENT:
        case LVM_SCROLL:
        case LVM_ENSUREVISIBLE:
        case LVM_SETITEMCOUNT:
        case LVM_SETCOLUMNWIDTH:
            paint_bars(window);
            break;
        case WM_PRINT:
            if ((lparam & PRF_NONCLIENT) && (!(lparam & PRF_CHECKVISIBLE) || IsWindowVisible(window))) {
                paint_bars(window, reinterpret_cast<HDC>(wparam));
            }
            break;
    }
    return result;
}

} // namespace

void style_scrollbars(HWND control) {
    constexpr UINT_PTR id = 1;
    DWORD_PTR installed = 0;
    if (control && !GetWindowSubclass(control, scrollbar_message, id, &installed)) {
        SetWindowSubclass(control, scrollbar_message, id, 0);
    }
}

} // namespace tajs::editor::theme
