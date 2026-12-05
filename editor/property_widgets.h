#pragma once

#include "editor/editor_theme.h"

#include <DirectXMath.h>
#include <commdlg.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

namespace tajs::editor {

inline float color_swatch_scale(DirectX::XMFLOAT3 color) {
    return std::max({1.0f, color.x, color.y, color.z});
}

inline COLORREF color_swatch(DirectX::XMFLOAT3 color) {
    const auto scale = color_swatch_scale(color);
    const auto channel = [scale](float component) {
        const float linear = component / scale;
        const float srgb = linear <= 0.0031308f ? linear * 12.92f : 1.055f * std::pow(linear, 1 / 2.4f) - 0.055f;
        return static_cast<unsigned>(std::lround(255 * std::clamp(srgb, 0.0f, 1.0f)));
    };
    return RGB(channel(color.x), channel(color.y), channel(color.z));
}

inline std::optional<DirectX::XMFLOAT3> pick_linear_color(HWND owner, DirectX::XMFLOAT3 current) {
    static std::array<COLORREF, 16> palette{};
    CHOOSECOLORW choice{};
    choice.lStructSize = sizeof(choice);
    choice.hwndOwner = owner;
    const auto original = color_swatch(current);
    choice.rgbResult = original;
    choice.lpCustColors = palette.data();
    choice.Flags = CC_RGBINIT | CC_FULLOPEN;
    if (!ChooseColorW(&choice) || choice.rgbResult == original) {
        return std::nullopt;
    }
    const auto scale = color_swatch_scale(current);
    const auto channel = [scale](unsigned value, unsigned before, float linear) {
        if (value == before) {
            return linear;
        }
        const float srgb = static_cast<float>(value) / 255;
        return scale * (srgb <= 0.04045f ? srgb / 12.92f : std::pow((srgb + 0.055f) / 1.055f, 2.4f));
    };
    return DirectX::XMFLOAT3{channel(GetRValue(choice.rgbResult), GetRValue(original), current.x),
                            channel(GetGValue(choice.rgbResult), GetGValue(original), current.y),
                            channel(GetBValue(choice.rgbResult), GetBValue(original), current.z)};
}

inline void paint_disclosure(const DRAWITEMSTRUCT &item, HFONT font, std::wstring_view label, bool expanded) {
    const auto style = theme::button_style(item);
    const auto rect = item.rcItem;
    theme::fill(item.hDC, rect, theme::panel);
    theme::rounded(item.hDC, rect, style.pressed ? theme::selected : theme::field);
    theme::label(item.hDC, font, {rect.left + 23, rect.top, rect.right - theme::space, rect.bottom},
                 label, theme::text);
    const auto previous_pen = SelectObject(item.hDC, GetStockObject(DC_PEN));
    SetDCPenColor(item.hDC, style.focused ? theme::accent : theme::muted);
    const auto x = rect.left + 11;
    const auto y = (rect.top + rect.bottom) / 2;
    const POINT down[]{{x - 4, y - 2}, {x, y + 2}, {x + 4, y - 2}};
    const POINT right[]{{x - 2, y - 4}, {x + 2, y}, {x - 2, y + 4}};
    Polyline(item.hDC, expanded ? down : right, 3);
    SelectObject(item.hDC, previous_pen);
    if (style.focused) {
        theme::fill(item.hDC, {rect.left + 23, rect.bottom - 3, rect.right - theme::space, rect.bottom - 2},
                    theme::accent);
    }
}

inline void paint_swatch(const DRAWITEMSTRUCT &item, HFONT font, COLORREF color) {
    const auto style = theme::button_style(item);
    theme::paint_button(item.hDC, font, item.rcItem, L"", style);
    if (!style.disabled) {
        auto chip = item.rcItem;
        InflateRect(&chip, -theme::space_small - 1, -theme::space_small - 1);
        theme::rounded(item.hDC, chip, theme::border, theme::space_small);
        InflateRect(&chip, -1, -1);
        theme::rounded(item.hDC, chip, color, theme::space_small);
    }
}

inline LRESULT CALLBACK property_button_message(HWND control, UINT message, WPARAM wparam, LPARAM lparam,
                                                UINT_PTR id, DWORD_PTR) {
    if (wparam == VK_RETURN) {
        if (message == WM_KEYDOWN && !(lparam & (1L << 30))) {
            SendMessageW(control, BM_CLICK, 0, 0);
        }
        if (message == WM_KEYDOWN || message == WM_CHAR) {
            return 0;
        }
    }
    if (message == WM_NCDESTROY) {
        RemoveWindowSubclass(control, property_button_message, id);
    }
    return DefSubclassProc(control, message, wparam, lparam);
}

} // namespace tajs::editor
