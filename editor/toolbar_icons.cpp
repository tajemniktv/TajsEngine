#include "editor/toolbar_icons.h"

#include <uxtheme.h>

#include <algorithm>
#include <array>
#include <utility>

namespace tajs::editor {
namespace {

struct Tool {
    Action action;
    const wchar_t *hint;
    bool icon = true;
    bool caption = false;
};

constexpr std::array tools{
    Tool{Action::MinimizeWindow, L"Minimize window"},
    Tool{Action::ToggleMaximizeWindow, L"Maximize or restore window"},
    Tool{Action::Close, L"Close window"},
    Tool{Action::Save, L"Save scene (Ctrl+S)", true, true},
    Tool{Action::Undo, L"Undo (Ctrl+Z)"},
    Tool{Action::Redo, L"Redo (Ctrl+Y)"},
    Tool{Action::ToggleViewportFocus, L"Toggle viewport focus (F11)"},
    Tool{Action::SelectTool, L"Select tool (V)"},
    Tool{Action::MoveTool, L"Move tool (G)"},
    Tool{Action::FrameSelection, L"Frame selection (F)"},
    Tool{Action::ToggleTransformSpace, L"Toggle between world and local move axes", false},
    Tool{Action::ShowAssets, L"Project content (Ctrl+Space)", true, true},
    Tool{Action::ToggleOutputLog, L"Output log (Ctrl+L)", true, true},
    Tool{Action::ToggleDiagnostics, L"GPU pass timings and render diagnostics", true, true},
    Tool{Action::ProjectScenes, L"Browse project scenes", true, true},
    Tool{Action::LayoutMenu, L"Workspace layout", true, true},
    Tool{Action::EditorSettings, L"Editor settings (Ctrl+,)"},
    Tool{Action::Settings, L"Scene settings", true, true},
    Tool{Action::Capture, L"Save viewport PNG (F12)", true, true},
    Tool{Action::AddMenu, L"Add to the scene", true, true},
    Tool{Action::ViewModeMenu, L"Choose viewport output (F7)", false},
    Tool{Action::ChooseParent, L"Set parent"},
    Tool{Action::DeleteObject, L"Delete selection (Delete)"},
};

void draw_icon(HDC dc, RECT bounds, Action action, COLORREF color, bool maximized = false) {
    const int x = (bounds.left + bounds.right) / 2;
    const int y = (bounds.top + bounds.bottom) / 2;
    const auto pen = CreatePen(PS_SOLID, 1, color);
    if (!pen) {
        return;
    }
    const auto old_pen = SelectObject(dc, pen);
    const auto old_brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    const auto line = [&](auto points) {
        for (auto &point : points) {
            point.x += x;
            point.y += y;
        }
        Polyline(dc, points.data(), static_cast<int>(points.size()));
    };
    switch (action) {
        case Action::MinimizeWindow:
            line(std::array{POINT{-6,0}, POINT{7,0}});
            break;
        case Action::ToggleMaximizeWindow:
            if (maximized) {
                line(std::array{POINT{-2,-3}, POINT{-2,-6}, POINT{6,-6}, POINT{6,2}, POINT{3,2}});
                Rectangle(dc, x - 5, y - 3, x + 4, y + 6);
            } else {
                Rectangle(dc, x - 5, y - 5, x + 6, y + 6);
            }
            break;
        case Action::Close:
            line(std::array{POINT{-5,-5}, POINT{6,6}});
            line(std::array{POINT{5,-5}, POINT{-6,6}});
            break;
        case Action::Save:
            line(std::array{POINT{-6,-7}, POINT{3,-7}, POINT{6,-4}, POINT{6,7}, POINT{-6,7}, POINT{-6,-7}});
            line(std::array{POINT{-3,6}, POINT{-3,1}, POINT{3,1}, POINT{3,6}});
            line(std::array{POINT{-3,-6}, POINT{-3,-3}, POINT{2,-3}});
            break;
        case Action::Undo:
        case Action::Redo: {
            const int side = action == Action::Undo ? 1 : -1;
            const POINT curve[]{{x - 6 * side, y - 3}, {x + 2 * side, y - 3},
                                {x + 7 * side, y - 4}, {x + 7 * side, y + 6}};
            PolyBezier(dc, curve, 4);
            line(std::array{POINT{-2 * side, -7}, POINT{-7 * side, -3}, POINT{-2 * side, 1}});
            break;
        }
        case Action::ToggleViewportFocus:
        case Action::FrameSelection:
            for (int side_x : {-1, 1}) {
                for (int side_y : {-1, 1}) {
                    line(std::array{POINT{7 * side_x, 2 * side_y}, POINT{7 * side_x, 7 * side_y},
                                    POINT{2 * side_x, 7 * side_y}});
                }
            }
            if (action == Action::FrameSelection) {
                Ellipse(dc, x - 2, y - 2, x + 3, y + 3);
            }
            break;
        case Action::SelectTool:
            line(std::array{POINT{-5,-7}, POINT{-5,6}, POINT{-1,2}, POINT{2,7}, POINT{4,6}, POINT{1,1},
                            POINT{6,1}, POINT{-5,-7}});
            break;
        case Action::MoveTool:
            line(std::array{POINT{-7,0}, POINT{7,0}});
            line(std::array{POINT{0,-7}, POINT{0,7}});
            line(std::array{POINT{-4,-3}, POINT{-7,0}, POINT{-4,3}});
            line(std::array{POINT{4,-3}, POINT{7,0}, POINT{4,3}});
            line(std::array{POINT{-3,-4}, POINT{0,-7}, POINT{3,-4}});
            line(std::array{POINT{-3,4}, POINT{0,7}, POINT{3,4}});
            break;
        case Action::ChooseParent:
            Rectangle(dc, x - 6, y - 7, x, y - 1);
            Rectangle(dc, x + 1, y + 2, x + 7, y + 8);
            line(std::array{POINT{-3,-2}, POINT{-3,5}, POINT{0,5}});
            break;
        case Action::DeleteObject:
            line(std::array{POINT{-5,-4}, POINT{-4,7}, POINT{4,7}, POINT{5,-4}});
            line(std::array{POINT{-7,-4}, POINT{7,-4}});
            line(std::array{POINT{-2,-5}, POINT{-2,-7}, POINT{2,-7}, POINT{2,-5}});
            break;
        case Action::ShowAssets:
            line(std::array{POINT{-7,-4}, POINT{-2,-4}, POINT{0,-2}, POINT{7,-2},
                            POINT{7,5}, POINT{-7,5}, POINT{-7,-4}});
            break;
        case Action::ToggleOutputLog:
            Rectangle(dc, x - 7, y - 5, x + 8, y + 6);
            line(std::array{POINT{-5,-2}, POINT{-2,0}, POINT{-5,2}});
            line(std::array{POINT{0,2}, POINT{5,2}});
            break;
        case Action::ProjectScenes:
            Rectangle(dc, x - 4, y - 6, x + 8, y + 3);
            line(std::array{POINT{-7,-2}, POINT{-7,6}, POINT{4,6}});
            break;
        case Action::LayoutMenu:
            Rectangle(dc, x - 7, y - 6, x + 8, y + 7);
            line(std::array{POINT{-2,-6}, POINT{-2,6}});
            line(std::array{POINT{-2,2}, POINT{7,2}});
            break;
        case Action::EditorSettings:
        case Action::Settings:
            for (int offset : {-5, 0, 5}) {
                const int thumb = offset == 0 ? 2 : -2;
                line(std::array{POINT{-7,offset}, POINT{7,offset}});
                Rectangle(dc, x + thumb - 1, y + offset - 1, x + thumb + 2, y + offset + 2);
            }
            break;
        case Action::ToggleDiagnostics:
            line(std::array{POINT{-7,0}, POINT{-3,0}, POINT{-1,-6}, POINT{2,5}, POINT{4,0}, POINT{7,0}});
            break;
        case Action::Capture:
            Rectangle(dc, x - 8, y - 5, x + 9, y + 7);
            Ellipse(dc, x - 3, y - 3, x + 4, y + 4);
            line(std::array{POINT{-5,-5}, POINT{-4,-7}, POINT{2,-7}, POINT{3,-5}});
            break;
        case Action::AddMenu:
            line(std::array{POINT{-6,0}, POINT{6,0}});
            line(std::array{POINT{0,-6}, POINT{0,6}});
            break;
        default:
            break;
    }
    SelectObject(dc, old_brush);
    SelectObject(dc, old_pen);
    DeleteObject(pen);
}

} // namespace

ToolbarIcons::~ToolbarIcons() {
    close();
}

void ToolbarIcons::open(HWND parent, HFONT font) {
    font_ = font;
    const INITCOMMONCONTROLSEX commons{sizeof(commons), ICC_BAR_CLASSES};
    if (!InitCommonControlsEx(&commons)) {
        return;
    }
    tooltip_ = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
                               CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, parent, nullptr,
                               GetModuleHandleW(nullptr), nullptr);
    if (tooltip_) {
        SetWindowTheme(tooltip_, L"", L"");
        SendMessageW(tooltip_, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
        SendMessageW(tooltip_, TTM_SETTIPBKCOLOR, theme::field, 0);
        SendMessageW(tooltip_, TTM_SETTIPTEXTCOLOR, theme::text, 0);
    }
}

void ToolbarIcons::close() {
    if (const auto tooltip = std::exchange(tooltip_, nullptr)) {
        DestroyWindow(tooltip);
    }
}

void ToolbarIcons::track(HWND button, Action action) const {
    const auto tool = std::ranges::find(tools, action, &Tool::action);
    if (!tooltip_ || tool == tools.end()) {
        return;
    }
    TOOLINFOW info{};
    info.cbSize = TTTOOLINFOW_V2_SIZE;
    info.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
    info.hwnd = GetParent(button);
    info.uId = reinterpret_cast<UINT_PTR>(button);
    info.lpszText = const_cast<LPWSTR>(tool->hint);
    SendMessageW(tooltip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&info));
}

bool ToolbarIcons::paint(const DRAWITEMSTRUCT &item, Action action, theme::ButtonStyle style) const {
    const auto tool = std::ranges::find(tools, action, &Tool::action);
    if (tool == tools.end() || !tool->icon) {
        return false;
    }
    const bool accent = !style.disabled && !style.pressed && (style.primary || style.selected);
    const auto color = style.disabled ? theme::muted : accent ? theme::canvas : theme::text;
    theme::paint_button(item.hDC, font_, item.rcItem, L"", style);
    if (tool->caption) {
        const auto area = item.rcItem;
        draw_icon(item.hDC, {area.left + 6, area.top, area.left + 24, area.bottom}, action, color);
        wchar_t caption[64]{};
        GetWindowTextW(item.hwndItem, caption, static_cast<int>(std::size(caption)));
        theme::label(item.hDC, font_, {area.left + 29, area.top, area.right - 7, area.bottom}, caption, color);
    } else {
        const bool maximized = action == Action::ToggleMaximizeWindow && IsZoomed(GetParent(item.hwndItem));
        draw_icon(item.hDC, item.rcItem, action, color, maximized);
    }
    return true;
}

} // namespace tajs::editor
