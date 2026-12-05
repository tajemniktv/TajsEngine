#pragma once

#include "editor/scrollbars.h"

#include <windows.h>
#include <dwmapi.h>
#include <commctrl.h>

#include <iterator>
#include <string_view>

namespace tajs::editor::theme {

// Frappé foreground colors over the workspace's violet-tinted surfaces.
inline constexpr COLORREF canvas = RGB(26, 26, 40);
inline constexpr COLORREF chrome = RGB(32, 32, 48);
inline constexpr COLORREF panel = RGB(40, 41, 58);
inline constexpr COLORREF field = RGB(55, 56, 76);
inline constexpr COLORREF border = RGB(66, 67, 88);
inline constexpr COLORREF selected = RGB(84, 71, 111);
inline constexpr COLORREF text = RGB(198, 208, 245);
inline constexpr COLORREF muted = RGB(165, 173, 206);
inline constexpr COLORREF accent = RGB(202, 158, 230);
inline constexpr COLORREF live = RGB(129, 200, 190);
inline constexpr COLORREF warning = RGB(239, 159, 118);
inline constexpr wchar_t font[] = L"Segoe UI Variable";

inline constexpr int space_small = 4;
inline constexpr int space = 8;
inline constexpr int space_large = 16;
inline constexpr int control_height = 28;
inline constexpr int corner_diameter = 12;

enum class FontRole { Body, Heading, Title };

inline int pixels(int size, UINT dpi) {
    return MulDiv(size, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI);
}

inline HFONT create_font(FontRole role, UINT dpi = USER_DEFAULT_SCREEN_DPI) {
    return CreateFontW(-pixels(role == FontRole::Title ? 17 : 15, dpi), 0, 0, 0,
                       role == FontRole::Body ? FW_NORMAL : FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       0, 0, CLEARTYPE_QUALITY, 0, font);
}

inline void title_bar(HWND window) {
    DwmSetWindowAttribute(window, DWMWA_CAPTION_COLOR, &chrome, sizeof(chrome));
    DwmSetWindowAttribute(window, DWMWA_TEXT_COLOR, &text, sizeof(text));
}

inline void fill(HDC dc, RECT rect, COLORREF color) {
    SetDCBrushColor(dc, color);
    FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

inline void rounded(HDC dc, RECT rect, COLORREF color, int radius = corner_diameter) {
    const auto brush = SelectObject(dc, GetStockObject(DC_BRUSH));
    const auto pen = SelectObject(dc, GetStockObject(NULL_PEN));
    SetDCBrushColor(dc, color);
    RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, radius, radius);
    SelectObject(dc, pen);
    SelectObject(dc, brush);
}

inline void framed(HDC dc, RECT rect, COLORREF color, int diameter = corner_diameter) {
    if (IsRectEmpty(&rect)) {
        return;
    }
    rounded(dc, rect, border, diameter);
    InflateRect(&rect, -1, -1);
    rounded(dc, rect, color, diameter - 2);
}

inline void label(HDC dc, HFONT font_handle, RECT rect, std::wstring_view value, COLORREF color, UINT align = DT_LEFT) {
    const auto previous = SelectObject(dc, font_handle);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    DrawTextW(dc, value.data(), static_cast<int>(value.size()), &rect,
              align | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(dc, previous);
}

struct ButtonStyle {
    bool selected = false;
    bool pressed = false;
    bool focused = false;
    bool disabled = false;
    bool primary = false;
    COLORREF surface = panel;
};

inline ButtonStyle button_style(const DRAWITEMSTRUCT &item, COLORREF surface = panel) {
    return {.pressed = (item.itemState & ODS_SELECTED) != 0,
            .focused = (item.itemState & ODS_FOCUS) != 0,
            .disabled = (item.itemState & ODS_DISABLED) != 0,
            .surface = surface};
}

inline void paint_button(HDC dc, HFONT typeface, RECT rect, std::wstring_view caption, ButtonStyle style) {
    const bool accented = !style.disabled && !style.pressed && (style.primary || style.selected);
    const auto background = style.disabled ? style.surface : style.pressed ? selected : accented ? accent : field;
    const auto foreground = style.disabled ? muted : accented ? canvas : text;
    fill(dc, rect, style.surface);
    rounded(dc, rect, background);
    label(dc, typeface, {rect.left + space_small, rect.top, rect.right - space_small, rect.bottom}, caption,
          foreground, DT_CENTER);
    if (style.focused) {
        fill(dc, {rect.left + space, rect.bottom - 3, rect.right - space, rect.bottom - 2},
             accented ? canvas : accent);
    }
}

inline bool is_text_field(HWND control) {
    wchar_t class_name[8]{};
    return control && GetClassNameW(control, class_name, static_cast<int>(std::size(class_name))) == 4 &&
           CompareStringOrdinal(class_name, 4, L"EDIT", 4, TRUE) == CSTR_EQUAL;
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
