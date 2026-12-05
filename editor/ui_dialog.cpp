#include "editor/ui_dialog.h"

#include "editor/editor_theme.h"
#include "engine/platform/window_appearance.h"

#include <algorithm>
#include <iterator>
#include <span>

namespace tajs::editor {
namespace {
constexpr int discard_id = 100;
constexpr DWORD dialog_style = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN | DS_MODALFRAME;

struct Action {
    int id;
    const wchar_t *label;
};

struct Dialog {
    const wchar_t *title;
    const wchar_t *message;
    std::span<const Action> actions;
    HFONT font = nullptr;
    int footer_top = 0;
    int separator = 1;
};

LRESULT CALLBACK dialog_button(HWND button, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR) {
    if (message != WM_PAINT && message != WM_PRINTCLIENT) {
        const auto result = DefSubclassProc(button, message, wparam, lparam);
        if (message == BM_SETSTATE || message == BM_SETSTYLE || message == WM_SETFOCUS ||
            message == WM_KILLFOCUS || message == WM_ENABLE) {
            InvalidateRect(button, nullptr, FALSE);
        }
        return result;
    }

    PAINTSTRUCT paint{};
    const auto dc = message == WM_PAINT ? BeginPaint(button, &paint) : reinterpret_cast<HDC>(wparam);
    RECT area{};
    GetClientRect(button, &area);
    wchar_t caption[32]{};
    GetWindowTextW(button, caption, static_cast<int>(std::size(caption)));
    const auto font = reinterpret_cast<HFONT>(SendMessageW(button, WM_GETFONT, 0, 0));
    theme::paint_button(dc, font, area, caption,
                        {.pressed = (SendMessageW(button, BM_GETSTATE, 0, 0) & BST_PUSHED) != 0,
                         .focused = GetFocus() == button,
                         .disabled = !IsWindowEnabled(button),
                         .primary = GetDlgCtrlID(button) == IDOK,
                         .surface = theme::chrome});
    if (message == WM_PAINT) {
        EndPaint(button, &paint);
    }
    return 0;
}

bool create_children(HWND window, Dialog &dialog) {
    const auto instance = GetModuleHandleW(nullptr);
    const auto dpi = GetDpiForWindow(window);
    const auto px = [dpi](int value) { return theme::pixels(value, dpi); };
    dialog.font = theme::create_font(theme::FontRole::Body, dpi);
    const auto font = dialog.font ? dialog.font : static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));

    const int width = px(452);
    const int padding = px(theme::space_large + theme::space_small);
    const int text_width = width - 2 * padding;
    RECT text{0, 0, text_width, 0};
    const auto dc = GetDC(window);
    const auto previous = SelectObject(dc, font);
    const int text_height = DrawTextW(dc, dialog.message, -1, &text, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
    SelectObject(dc, previous);
    ReleaseDC(window, dc);

    RECT anchor{};
    const HWND owner = GetWindow(window, GW_OWNER);
    const auto monitor = MonitorFromWindow(owner ? owner : GetForegroundWindow(), MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO monitor_info{.cbSize = sizeof(MONITORINFO)};
    if (!GetMonitorInfoW(monitor, &monitor_info)) {
        return false;
    }
    if (!owner || !GetWindowRect(owner, &anchor)) {
        anchor = monitor_info.rcWork;
    }
    const auto work = monitor_info.rcWork;
    const int maximum_text_height = std::max(px(24), static_cast<int>(work.bottom - work.top) / 2);
    const int body_height = std::clamp(text_height, px(24), maximum_text_height);
    const bool scroll_text = text_height > maximum_text_height;
    dialog.footer_top = 2 * padding + body_height;
    dialog.separator = std::max(1, px(1));
    RECT bounds{0, 0, width, dialog.footer_top + px(56)};
    const auto style = static_cast<DWORD>(GetWindowLongW(window, GWL_STYLE));
    const auto ex_style = static_cast<DWORD>(GetWindowLongW(window, GWL_EXSTYLE));
    AdjustWindowRectExForDpi(&bounds, style, FALSE, ex_style, dpi);
    const auto outer_width = bounds.right - bounds.left;
    const auto outer_height = bounds.bottom - bounds.top;
    SetWindowPos(window, nullptr,
                 std::clamp((anchor.left + anchor.right - outer_width) / 2, work.left,
                            std::max(work.left, work.right - outer_width)),
                 std::clamp((anchor.top + anchor.bottom - outer_height) / 2, work.top,
                            std::max(work.top, work.bottom - outer_height)),
                 outer_width, outer_height, SWP_NOACTIVATE | SWP_NOZORDER);
    SetWindowTextW(window, dialog.title);

    constexpr DWORD child_style = WS_CHILD | WS_VISIBLE;
    const auto copy = CreateWindowExW(0, scroll_text ? L"EDIT" : L"STATIC", dialog.message,
                                      child_style | (scroll_text ? WS_VSCROLL | WS_TABSTOP | ES_MULTILINE | ES_READONLY
                                                                 : SS_LEFT | SS_NOPREFIX),
                                      padding, padding, text_width, body_height, window, nullptr, instance, nullptr);
    if (!copy) {
        return false;
    }
    SendMessageW(copy, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
    if (scroll_text) {
        theme::style_scrollbars(copy);
    }

    const int button_width = px(92);
    const int gap = px(theme::space);
    int x = width - padding - (button_width + gap) * static_cast<int>(dialog.actions.size()) + gap;
    for (const auto &action : dialog.actions) {
        const auto button = CreateWindowExW(0, L"BUTTON", action.label,
                                            child_style | WS_TABSTOP | (action.id == IDOK ? BS_DEFPUSHBUTTON
                                                                                          : BS_PUSHBUTTON),
                                            x, dialog.footer_top + px(14), button_width, px(theme::control_height), window,
                                            reinterpret_cast<HMENU>(static_cast<INT_PTR>(action.id)), instance, nullptr);
        if (!button || !SetWindowSubclass(button, dialog_button, 1, 0)) {
            return false;
        }
        SendMessageW(button, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
        x += button_width + gap;
    }
    return true;
}

INT_PTR CALLBACK dialog_message(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_INITDIALOG) {
        auto &dialog = *reinterpret_cast<Dialog *>(lparam);
        SetWindowLongPtrW(window, DWLP_USER, lparam);
        SetPropW(window, platform::native_appearance_property, reinterpret_cast<HANDLE>(1));
        const BOOL dark = TRUE;
        DwmSetWindowAttribute(window, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
        theme::title_bar(window);
        if (!create_children(window, dialog)) {
            EndDialog(window, -1);
            return FALSE;
        }
        SendMessageW(window, DM_SETDEFID, IDOK, 0);
        SetFocus(GetDlgItem(window, IDOK));
        return FALSE;
    }
    const auto *dialog = reinterpret_cast<const Dialog *>(GetWindowLongPtrW(window, DWLP_USER));
    switch (message) {
        case WM_ERASEBKGND:
            return TRUE;
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            const auto dc = BeginPaint(window, &paint);
            RECT area{};
            GetClientRect(window, &area);
            theme::fill(dc, area, theme::panel);
            if (dialog) {
                theme::fill(dc, {0, dialog->footer_top, area.right, area.bottom}, theme::chrome);
                theme::fill(dc, {0, dialog->footer_top, area.right, dialog->footer_top + dialog->separator}, theme::border);
            }
            EndPaint(window, &paint);
            return TRUE;
        }
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLOREDIT: {
            const auto dc = reinterpret_cast<HDC>(wparam);
            SetTextColor(dc, theme::text);
            SetBkColor(dc, theme::panel);
            SetDCBrushColor(dc, theme::panel);
            return reinterpret_cast<INT_PTR>(GetStockObject(DC_BRUSH));
        }
        case WM_COMMAND:
            if (dialog && HIWORD(wparam) == BN_CLICKED) {
                const int id = LOWORD(wparam);
                if (id == IDCANCEL || std::ranges::any_of(dialog->actions, [id](const Action &action) {
                    return action.id == id;
                })) {
                    EndDialog(window, id);
                    return TRUE;
                }
            }
            return FALSE;
        case WM_CLOSE:
            EndDialog(window, IDCANCEL);
            return TRUE;
        case WM_NCDESTROY:
            RemovePropW(window, platform::native_appearance_property);
            return FALSE;
        default:
            return FALSE;
    }
}

INT_PTR show_dialog(HWND owner, Dialog dialog) {
    const struct alignas(DWORD) {
        DLGTEMPLATE window{.style = dialog_style};
        WORD menu = 0;
        WORD window_class = 0;
        WORD caption = 0;
    } dialog_template;
    const auto result = DialogBoxIndirectParamW(GetModuleHandleW(nullptr), &dialog_template.window, owner,
                                                dialog_message, reinterpret_cast<LPARAM>(&dialog));
    if (dialog.font) {
        DeleteObject(dialog.font);
    }
    return result;
}
} // namespace

UnsavedDecision ask_to_save(HWND owner, const std::wstring &prompt) {
    constexpr Action actions[]{{IDOK, L"Save"}, {discard_id, L"Discard"}, {IDCANCEL, L"Cancel"}};
    switch (show_dialog(owner, {L"Unsaved changes", prompt.c_str(), actions})) {
        case IDOK: return UnsavedDecision::Save;
        case discard_id: return UnsavedDecision::Discard;
        default: return UnsavedDecision::Cancel;
    }
}

void show_editor_error(HWND owner, const wchar_t *title, const std::wstring &message) {
    constexpr Action actions[]{{IDOK, L"OK"}};
    if (show_dialog(owner, {title, message.c_str(), actions}) == -1) {
        MessageBoxW(owner, message.c_str(), title, MB_OK | MB_ICONERROR);
    }
}

} // namespace tajs::editor
