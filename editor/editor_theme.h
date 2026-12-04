#pragma once

#include "editor/scrollbars.h"

#include <windows.h>
#include <dwmapi.h>
#include <commctrl.h>

#include <string_view>

namespace tajs::editor::theme {

// Catppuccin Frappé, https://catppuccin.com/palette/
inline constexpr COLORREF canvas = RGB(35, 38, 52);
inline constexpr COLORREF chrome = RGB(41, 44, 60);
inline constexpr COLORREF panel = RGB(48, 52, 70);
inline constexpr COLORREF field = RGB(65, 69, 89);
inline constexpr COLORREF border = RGB(81, 87, 109);
inline constexpr COLORREF selected = RGB(98, 104, 128);
inline constexpr COLORREF text = RGB(198, 208, 245);
inline constexpr COLORREF muted = RGB(165, 173, 206);
inline constexpr COLORREF accent = RGB(202, 158, 230);
inline constexpr COLORREF live = RGB(129, 200, 190);
inline constexpr COLORREF warning = RGB(239, 159, 118);
inline constexpr wchar_t font[] = L"Segoe UI Variable";

inline void title_bar(HWND window) {
    DwmSetWindowAttribute(window, DWMWA_CAPTION_COLOR, &chrome, sizeof(chrome));
    DwmSetWindowAttribute(window, DWMWA_TEXT_COLOR, &text, sizeof(text));
}

inline void fill(HDC dc, RECT rect, COLORREF color) {
    SetDCBrushColor(dc, color);
    FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

inline void rounded(HDC dc, RECT rect, COLORREF color, int radius = 12) {
    const auto brush = SelectObject(dc, GetStockObject(DC_BRUSH));
    const auto pen = SelectObject(dc, GetStockObject(NULL_PEN));
    SetDCBrushColor(dc, color);
    RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, radius, radius);
    SelectObject(dc, pen);
    SelectObject(dc, brush);
}

inline void label(HDC dc, HFONT font_handle, RECT rect, std::wstring_view value, COLORREF color, UINT align = DT_LEFT) {
    const auto previous = SelectObject(dc, font_handle);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    DrawTextW(dc, value.data(), static_cast<int>(value.size()), &rect,
              align | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(dc, previous);
}

inline LRESULT CALLBACK combo_message(HWND control, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR) {
    if (message == WM_LBUTTONDOWN || message == WM_KEYDOWN || message == WM_SYSKEYDOWN || message == CB_SHOWDROPDOWN) {
        COMBOBOXINFO popup{.cbSize = sizeof(popup)};
        if (GetComboBoxInfo(control, &popup)) {
            style_scrollbars(popup.hwndList);
        }
    }
    const auto result = DefSubclassProc(control, message, wparam, lparam);
    if (message != WM_PAINT && message != WM_PRINTCLIENT) {
        return result;
    }
    COMBOBOXINFO info{.cbSize = sizeof(info)};
    if (!GetComboBoxInfo(control, &info)) {
        return result;
    }
    style_scrollbars(info.hwndList);
    const auto dc = message == WM_PAINT ? GetDC(control) : reinterpret_cast<HDC>(wparam);
    if (!dc) {
        return result;
    }
    const auto rect = info.rcButton;
    fill(dc, rect, field);
    const int x = (rect.left + rect.right) / 2;
    const int y = (rect.top + rect.bottom) / 2;
    const auto pen = SelectObject(dc, GetStockObject(DC_PEN));
    SetDCPenColor(dc, IsWindowEnabled(control) ? text : muted);
    const POINT caret[]{{x - 4, y - 2}, {x, y + 2}, {x + 4, y - 2}};
    Polyline(dc, caret, 3);
    SelectObject(dc, pen);
    RECT outline{};
    GetClientRect(control, &outline);
    SetDCBrushColor(dc, GetFocus() == control ? accent : border);
    FrameRect(dc, &outline, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    if (message == WM_PAINT) {
        ReleaseDC(control, dc);
    }
    return result;
}

inline LRESULT CALLBACK search_message(HWND control, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR context) {
    const auto result = DefSubclassProc(control, message, wparam, lparam);
    if (message == WM_SETFOCUS || message == WM_KILLFOCUS) {
        InvalidateRect(control, nullptr, TRUE);
    }
    if ((message == WM_PAINT || message == WM_PRINTCLIENT) && GetWindowTextLengthW(control) == 0) {
        const auto dc = message == WM_PAINT ? GetDC(control) : reinterpret_cast<HDC>(wparam);
        if (dc) {
            RECT area{};
            GetClientRect(control, &area);
            const bool focused = GetFocus() == control;
            area.left = focused ? 10 : 0;
            fill(dc, area, field);
            area.left = focused ? 12 : 7;
            label(dc, reinterpret_cast<HFONT>(SendMessageW(control, WM_GETFONT, 0, 0)), area,
                  reinterpret_cast<const wchar_t *>(context), muted);
            if (message == WM_PAINT) {
                ReleaseDC(control, dc);
            }
        }
    }
    return result;
}

} // namespace tajs::editor::theme
