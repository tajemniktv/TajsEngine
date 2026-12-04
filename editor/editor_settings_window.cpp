#include "editor/editor_settings_window.h"

#include "editor/scene_tools.h"
#include "engine/platform/window_appearance.h"

#include <charconv>
#include <cmath>
#include <format>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace tajs::editor {
namespace {
constexpr wchar_t window_class[] = L"TajsEngineEditorSettings";
constexpr int realtime = 1000, vsync = 1001, timings = 1002, meters = 1003, frame_limit = 1004, fly_speed = 1005;
constexpr int restore = 1006;

HWND control(HWND parent, const wchar_t *type, const wchar_t *text, int id, DWORD style, int x, int y, int width, int height) {
    const auto child = CreateWindowExW(0, type, text, WS_CHILD | WS_VISIBLE | style, x, y, width, height,
                                       parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                       GetModuleHandleW(nullptr), nullptr);
    if (!child) {
        throw std::runtime_error("Could not create an editor settings control.");
    }
    SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), FALSE);
    return child;
}

template<class T>
bool read_number(HWND window, int id, T &value) {
    wchar_t buffer[64]{};
    GetDlgItemTextW(window, id, buffer, static_cast<int>(std::size(buffer)));
    const auto text = utf8(buffer);
    const auto first = text.find_first_not_of(" \t");
    if (first == std::string::npos) {
        return false;
    }
    const auto end = text.data() + text.find_last_not_of(" \t") + 1;
    const auto [parsed, error] = std::from_chars(text.data() + first, end, value);
    return error == std::errc{} && parsed == end;
}
} // namespace

EditorSettingsWindow::~EditorSettingsWindow() {
    if (window_) {
        DestroyWindow(window_);
    }
}

void EditorSettingsWindow::show(HWND owner, const EditorPreferences &preferences,
                                 std::function<void(EditorPreferences)> apply) {
    if (window_) {
        SetForegroundWindow(window_);
        return;
    }
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW registered{};
    if (!GetClassInfoW(instance, window_class, &registered)) {
        const WNDCLASSW descriptor{.lpfnWndProc = procedure, .hInstance = instance,
                                   .hCursor = LoadCursorW(nullptr, IDC_ARROW),
                                   .hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1),
                                   .lpszClassName = window_class};
        if (!RegisterClassW(&descriptor)) {
            throw std::runtime_error("Could not register Editor Settings.");
        }
    }

    constexpr DWORD style = WS_CAPTION | WS_SYSMENU | WS_POPUP | WS_CLIPCHILDREN;
    RECT size{0, 0, 412, 294};
    AdjustWindowRectEx(&size, style, FALSE, WS_EX_CONTROLPARENT);
    RECT parent{};
    GetWindowRect(owner, &parent);
    const int width = size.right - size.left;
    const int height = size.bottom - size.top;
    apply_ = std::move(apply);
    if (!CreateWindowExW(WS_EX_CONTROLPARENT, window_class, L"Editor Settings", style,
                        (parent.left + parent.right - width) / 2, (parent.top + parent.bottom - height) / 2,
                        width, height, owner, nullptr, instance, this)) {
        throw std::runtime_error("Could not open Editor Settings.");
    }

    try {
        constexpr DWORD checkbox = WS_TABSTOP | BS_AUTOCHECKBOX;
        control(window_, L"BUTTON", L"Render viewport in real time", realtime, checkbox, 18, 14, 370, 24);
        control(window_, L"BUTTON", L"VSync", vsync, checkbox, 18, 42, 370, 24);
        control(window_, L"BUTTON", L"Show GPU timings", timings, checkbox, 18, 70, 370, 24);
        control(window_, L"STATIC", L"Frame limit (FPS, 0 for unlimited)", 0, 0, 18, 105, 272, 22);
        const auto limit = control(window_, L"EDIT", L"", frame_limit, WS_TABSTOP | WS_BORDER | ES_NUMBER | ES_RIGHT,
                                   297, 102, 96, 26);
        SendMessageW(limit, EM_SETLIMITTEXT, 4, 0);
        control(window_, L"STATIC", L"Fly speed (m/s)", 0, 0, 18, 147, 240, 22);
        const auto speed = control(window_, L"EDIT", L"", fly_speed, WS_TABSTOP | WS_BORDER | ES_AUTOHSCROLL | ES_RIGHT,
                                   297, 144, 96, 26);
        SendMessageW(speed, EM_SETLIMITTEXT, 32, 0);
        control(window_, L"BUTTON", L"Always show meters", meters, checkbox, 18, 185, 370, 24);
        control(window_, L"BUTTON", L"Restore defaults", restore, WS_TABSTOP, 18, 246, 130, 28);
        control(window_, L"BUTTON", L"Apply", IDOK, WS_TABSTOP | BS_DEFPUSHBUTTON, 226, 246, 77, 28);
        control(window_, L"BUTTON", L"Close", IDCANCEL, WS_TABSTOP, 316, 246, 77, 28);
    } catch (...) {
        DestroyWindow(window_);
        throw;
    }
    fill(preferences);
    ShowWindow(window_, SW_SHOW);
    SetFocus(GetDlgItem(window_, realtime));
}

void EditorSettingsWindow::fill(const EditorPreferences &preferences) {
    CheckDlgButton(window_, realtime, preferences.realtime_viewport ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(window_, vsync, preferences.vsync ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(window_, timings, preferences.gpu_timings ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(window_, meters, preferences.always_meters ? BST_CHECKED : BST_UNCHECKED);
    SetDlgItemInt(window_, frame_limit, preferences.frame_limit, FALSE);
    SetDlgItemTextW(window_, fly_speed, std::format(L"{:.9g}", preferences.camera_speed_mps).c_str());
}

EditorPreferences EditorSettingsWindow::read() const {
    EditorPreferences preferences;
    preferences.realtime_viewport = IsDlgButtonChecked(window_, realtime) == BST_CHECKED;
    preferences.vsync = IsDlgButtonChecked(window_, vsync) == BST_CHECKED;
    preferences.gpu_timings = IsDlgButtonChecked(window_, timings) == BST_CHECKED;
    preferences.always_meters = IsDlgButtonChecked(window_, meters) == BST_CHECKED;
    if (!read_number(window_, frame_limit, preferences.frame_limit) ||
        preferences.frame_limit > EditorPreferences::max_frame_limit) {
        throw std::invalid_argument("Enter a frame limit from 0 to 1000.");
    }
    if (!read_number(window_, fly_speed, preferences.camera_speed_mps) ||
        !std::isfinite(preferences.camera_speed_mps) || preferences.camera_speed_mps <= 0) {
        throw std::invalid_argument("Enter a positive fly speed in meters per second.");
    }
    return preferences;
}

LRESULT CALLBACK EditorSettingsWindow::procedure(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE) {
        const auto create = reinterpret_cast<const CREATESTRUCTW *>(lparam);
        auto *self = static_cast<EditorSettingsWindow *>(create->lpCreateParams);
        self->window_ = hwnd;
        SetPropW(hwnd, platform::native_appearance_property, reinterpret_cast<HANDLE>(1));
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    auto *self = reinterpret_cast<EditorSettingsWindow *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    return self ? self->message(message, wparam, lparam) : DefWindowProcW(hwnd, message, wparam, lparam);
}

LRESULT EditorSettingsWindow::message(UINT type, WPARAM wparam, LPARAM lparam) {
    if (type == WM_COMMAND && HIWORD(wparam) == BN_CLICKED) {
        switch (LOWORD(wparam)) {
            case IDOK:
                try {
                    apply_(read());
                } catch (const std::exception &error) {
                    MessageBoxW(window_, wide(error.what()).c_str(), L"Editor Settings", MB_OK | MB_ICONERROR);
                }
                return 0;
            case IDCANCEL: DestroyWindow(window_); return 0;
            case restore: fill(EditorPreferences{}); return 0;
        }
    } else if (type == WM_NCDESTROY) {
        const auto window = std::exchange(window_, nullptr);
        RemovePropW(window, platform::native_appearance_property);
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        return DefWindowProcW(window, type, wparam, lparam);
    }
    return DefWindowProcW(window_, type, wparam, lparam);
}

} // namespace tajs::editor
