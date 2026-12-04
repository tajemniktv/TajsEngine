#include "editor/scrollbars.h"

#include "editor/editor_theme.h"
#include "engine/platform/window_appearance.h"

#include <oleacc.h>

#include <algorithm>
#include <new>

namespace tajs::editor::theme {
namespace {
constexpr UINT_PTR tracking_timer = 0x54415342;
constexpr wchar_t overlay_class[] = L"TajsEngineScrollbarPaint";

struct Scrollbar {
    RECT area{};
    int line_button = 0;
    int thumb_start = 0;
    int thumb_end = 0;
    DWORD state[CCHILDREN_SCROLLBAR + 1]{};
};

bool read_bar(HWND window, LONG id, Scrollbar &bar) {
    SCROLLBARINFO info{.cbSize = sizeof(info)};
    if (!GetScrollBarInfo(window, id, &info) ||
        (info.rgstate[0] & (STATE_SYSTEM_INVISIBLE | STATE_SYSTEM_OFFSCREEN)) || IsRectEmpty(&info.rcScrollBar)) {
        return false;
    }
    bar.area = info.rcScrollBar;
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

// Keep the pixels in a separate compositor surface. USER can repaint its scrollbar
// during drag tracking or wheel scrolling without overwriting the editor's paint.
class BarOverlay {
public:
    explicit BarOverlay(bool vertical) : vertical_(vertical) {}
    ~BarOverlay() {
        if (window_) {
            DestroyWindow(window_);
        }
    }

    void hide() const {
        if (window_ && IsWindowVisible(window_)) {
            ShowWindow(window_, SW_HIDE);
        }
    }

    void update(HWND target, Scrollbar bar, const RECT &bounds, POINT cursor) {
        if (!window_ && !create(target)) {
            return;
        }
        POINT position{bounds.left, bounds.top};
        if (child_) {
            MapWindowPoints(nullptr, GetParent(window_), &position, 1);
        }
        const SIZE size{bounds.right - bounds.left, bounds.bottom - bounds.top};
        OffsetRect(&bar.area, -bounds.left, -bounds.top);
        cursor.x -= bounds.left;
        cursor.y -= bounds.top;
        const auto hovered = hit_part(bar, cursor);
        const bool showing = IsWindowVisible(window_) != FALSE;
        const bool moved = position.x != position_.x || position.y != position_.y ||
                           size.cx != size_.cx || size.cy != size_.cy;
        const bool changed = !EqualRect(&bar.area, &bar_.area) || bar.line_button != bar_.line_button ||
                             bar.thumb_start != bar_.thumb_start || bar.thumb_end != bar_.thumb_end ||
                             !std::ranges::equal(bar.state, bar_.state) || hovered != hovered_;
        position_ = position;
        size_ = size;
        hovered_ = hovered;
        cursor_ = cursor;
        bar_ = bar;
        if (!showing || moved) {
            SetWindowPos(window_, topmost_ ? HWND_TOPMOST : HWND_TOP, position.x, position.y, size.cx, size.cy,
                         SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
        }
        if (!showing || moved || changed) {
            RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
        }
    }

private:
    int hit_part(const Scrollbar &bar, POINT cursor) const {
        if (!PtInRect(&bar.area, cursor)) {
            return 0;
        }
        const int offset = vertical_ ? cursor.y - bar.area.top : cursor.x - bar.area.left;
        const int length = vertical_ ? bar.area.bottom - bar.area.top : bar.area.right - bar.area.left;
        if (offset < bar.line_button) {
            return 1;
        }
        if (offset >= length - bar.line_button) {
            return 5;
        }
        return offset >= bar.thumb_start && offset < bar.thumb_end ? 3 : 0;
    }

    bool create(HWND target) {
        const auto instance = GetModuleHandleW(nullptr);
        WNDCLASSW registered{};
        if (!GetClassInfoW(instance, overlay_class, &registered)) {
            const WNDCLASSW descriptor{.lpfnWndProc = procedure, .hInstance = instance, .lpszClassName = overlay_class};
            if (!RegisterClassW(&descriptor)) {
                return false;
            }
        }
        const HWND parent = GetParent(target);
        // ComboLBox dropdowns have WS_CHILD but appear directly on the desktop.
        child_ = (GetWindowLongPtrW(target, GWL_STYLE) & WS_CHILD) && parent != GetDesktopWindow();
        topmost_ = !child_ && (GetWindowLongPtrW(target, GWL_EXSTYLE) & WS_EX_TOPMOST);
        const auto owner = child_ ? parent : target;
        const DWORD extended = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | (child_ ? 0 : WS_EX_TOOLWINDOW);
        const auto overlay = CreateWindowExW(extended, overlay_class, L"", child_ ? WS_CHILD : WS_POPUP,
                                         0, 0, 0, 0, owner, nullptr, instance, this);
        if (!overlay) {
            return false;
        }
        if (!SetLayeredWindowAttributes(overlay, 0, 255, LWA_ALPHA)) {
            DestroyWindow(overlay);
            return false;
        }
        return true;
    }

    static LRESULT CALLBACK procedure(HWND window, UINT type, WPARAM wparam, LPARAM lparam) {
        if (type == WM_NCCREATE) {
            const auto create = reinterpret_cast<const CREATESTRUCTW *>(lparam);
            auto *self = static_cast<BarOverlay *>(create->lpCreateParams);
            self->window_ = window;
            SetPropW(window, platform::native_appearance_property, reinterpret_cast<HANDLE>(1));
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        auto *self = reinterpret_cast<BarOverlay *>(GetWindowLongPtrW(window, GWLP_USERDATA));
        switch (type) {
            case WM_NCHITTEST: return HTTRANSPARENT;
            case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
            case WM_ERASEBKGND: return 1;
            case WM_NCDESTROY:
                if (self) {
                    self->window_ = nullptr;
                }
                RemovePropW(window, platform::native_appearance_property);
                SetWindowLongPtrW(window, GWLP_USERDATA, 0);
                break;
            case WM_PAINT: {
                PAINTSTRUCT paint{};
                const auto dc = BeginPaint(window, &paint);
                RECT client{};
                GetClientRect(window, &client);
                fill(dc, client, canvas);
                if (self) {
                    draw_bar(dc, self->bar_, self->vertical_, self->cursor_);
                }
                EndPaint(window, &paint);
                return 0;
            }
        }
        return DefWindowProcW(window, type, wparam, lparam);
    }

    HWND window_ = nullptr;
    bool vertical_;
    bool child_ = false;
    bool topmost_ = false;
    POINT position_{};
    SIZE size_{};
    POINT cursor_{};
    Scrollbar bar_{};
    int hovered_ = 0;
};

struct StyledScrollbars {
    BarOverlay vertical{true};
    BarOverlay horizontal{false};

    void update(HWND window) {
        if (!IsWindowVisible(window)) {
            vertical.hide();
            horizontal.hide();
            return;
        }
        Scrollbar v, h;
        const auto style = GetWindowLongPtrW(window, GWL_STYLE);
        const bool show_vertical = (style & WS_VSCROLL) && read_bar(window, OBJID_VSCROLL, v);
        const bool show_horizontal = (style & WS_HSCROLL) && read_bar(window, OBJID_HSCROLL, h);
        POINT cursor{};
        GetCursorPos(&cursor);
        if (show_vertical) {
            vertical.update(window, v, v.area, cursor);
        } else {
            vertical.hide();
        }
        if (show_horizontal) {
            auto bounds = h.area;
            if (show_vertical) {
                bounds.left = std::min(bounds.left, v.area.left);
                bounds.right = std::max(bounds.right, v.area.right);
            }
            horizontal.update(window, h, bounds, cursor);
        } else {
            horizontal.hide();
        }
    }
};

LRESULT CALLBACK scrollbar_message(HWND window, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR context) {
    auto *self = reinterpret_cast<StyledScrollbars *>(context);
    const auto attached = [&] {
        DWORD_PTR current = 0;
        return GetWindowSubclass(window, scrollbar_message, id, &current) && current == context;
    };
    if (message == WM_NCDESTROY) {
        KillTimer(window, tracking_timer);
        RemoveWindowSubclass(window, scrollbar_message, id);
        delete self;
        return DefSubclassProc(window, message, wparam, lparam);
    }
    if (message == WM_TIMER && wparam == tracking_timer) {
        self->update(window);
        return 0;
    }
    if ((message == WM_NCLBUTTONDOWN || message == WM_NCLBUTTONDBLCLK) && (wparam == HTVSCROLL || wparam == HTHSCROLL)) {
        // USER tracks a native drag in a modal loop and paints the moving thumb itself.
        SetTimer(window, tracking_timer, 16, nullptr);
        const auto result = DefSubclassProc(window, message, wparam, lparam);
        if (attached()) {
            KillTimer(window, tracking_timer);
            self->update(window);
        }
        return result;
    }
    // Let the native control process the scroll or layout change before reading its thumb geometry.
    const auto result = DefSubclassProc(window, message, wparam, lparam);
    if (!attached()) {
        return result;
    }
    switch (message) {
        case WM_NCMOUSEMOVE: {
            TRACKMOUSEEVENT tracking{sizeof(tracking), TME_NONCLIENT | TME_LEAVE, window, 0};
            TrackMouseEvent(&tracking);
            self->update(window);
            break;
        }
        case WM_NCPAINT:
        case WM_NCACTIVATE:
        case WM_NCMOUSELEAVE:
        case WM_CAPTURECHANGED:
        case WM_CANCELMODE:
        case WM_PAINT:
        case WM_SIZE:
        case WM_WINDOWPOSCHANGED:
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
            self->update(window);
            break;
    }
    return result;
}

} // namespace

void style_scrollbars(HWND control) {
    constexpr UINT_PTR id = 1;
    DWORD_PTR installed = 0;
    if (control && !GetWindowSubclass(control, scrollbar_message, id, &installed)) {
        auto *scrollbars = new (std::nothrow) StyledScrollbars;
        if (scrollbars && !SetWindowSubclass(control, scrollbar_message, id, reinterpret_cast<DWORD_PTR>(scrollbars))) {
            delete scrollbars;
        }
    }
}

} // namespace tajs::editor::theme
