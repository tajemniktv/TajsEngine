#include "engine/platform/window.h"

#include <commdlg.h>
#include <windowsx.h>

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace tajs::platform {
namespace {
constexpr wchar_t class_name[] = L"TajsEngineViewer";
}

Window::Window(HMENU menu) {
    const auto instance = GetModuleHandleW(nullptr);
    const WNDCLASSW window_class{
        .lpfnWndProc = procedure,
        .hInstance = instance,
        .hCursor = LoadCursorW(nullptr, IDC_ARROW),
        .lpszClassName = class_name
    };
    if (!RegisterClassW(&window_class)) {
        DestroyMenu(menu);
        throw std::runtime_error("Could not register the viewer window.");
    }
    RECT desired{0, 0, 1280, 720};
    AdjustWindowRect(&desired, WS_OVERLAPPEDWINDOW, TRUE);
    window_ = CreateWindowExW(0, class_name, L"TajsEngine", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                              desired.right - desired.left, desired.bottom - desired.top,
                              nullptr, menu, instance, this);
    if (!window_) {
        DestroyMenu(menu);
        throw std::runtime_error("Could not create the viewer window.");
    }
    ShowWindow(window_, SW_SHOW);
}

Window::~Window() {
    if (window_) {
        DestroyWindow(window_);
    }
}

bool Window::poll() const {
    MSG message;
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        if (message.message == WM_QUIT) {
            return false;
        }
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return true;
}

unsigned Window::take_command() {
    return std::exchange(command_, 0);
}

bool Window::take_key(unsigned key) {
    return std::exchange(pressed_[key], false);
}

bool Window::take_redraw() {
    return std::exchange(redraw_, false);
}

bool Window::down(int key) const {
    return GetForegroundWindow() == window_ && GetKeyState(key) < 0;
}

POINT Window::take_mouse_delta() {
    return std::exchange(mouse_delta_, POINT{});
}

SIZE Window::client_size() const {
    RECT rect{};
    if (!IsIconic(window_)) {
        GetClientRect(window_, &rect);
    }
    return {rect.right, rect.bottom};
}

void Window::title(const std::wstring &text) const {
    SetWindowTextW(window_, text.c_str());
}

std::filesystem::path Window::select_scene() const {
    return file_dialog(false, {});
}

std::filesystem::path Window::select_capture(const std::wstring &filename) const {
    return file_dialog(true, filename);
}

std::filesystem::path Window::file_dialog(bool save, const std::wstring &filename) const {
    std::array<wchar_t, 32'768> buffer{};
    std::copy_n(filename.begin(), std::min(filename.size(), buffer.size() - 1), buffer.begin());
    OPENFILENAMEW options{};
    options.lStructSize = sizeof(options);
    options.hwndOwner = window_;
    options.lpstrFilter = save ? L"PNG image (*.png)\0*.png\0\0" : L"TajsEngine scene (*.scene)\0*.scene\0\0";
    options.lpstrFile = buffer.data();
    options.nMaxFile = static_cast<DWORD>(buffer.size());
    options.lpstrDefExt = save ? L"png" : L"scene";
    options.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST |
                    (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    if (save ? GetSaveFileNameW(&options) : GetOpenFileNameW(&options)) {
        return buffer.data();
    }
    if (CommDlgExtendedError()) {
        throw std::runtime_error("Could not open the file picker.");
    }
    return {};
}

LRESULT CALLBACK Window::procedure(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE) {
        auto *window = static_cast<Window *>(reinterpret_cast<CREATESTRUCTW *>(lparam)->lpCreateParams);
        window->window_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(window));
    }
    auto *window = reinterpret_cast<Window *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    return window ? window->on_message(message, wparam, lparam) : DefWindowProcW(hwnd, message, wparam, lparam);
}

LRESULT Window::on_message(UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
        case WM_CLOSE:
            DestroyWindow(window_);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        case WM_NCDESTROY: {
            const auto handle = std::exchange(window_, nullptr);
            SetWindowLongPtrW(handle, GWLP_USERDATA, 0);
            return DefWindowProcW(handle, message, wparam, lparam);
        }
        case WM_GETMINMAXINFO: {
            auto &limits = *reinterpret_cast<MINMAXINFO *>(lparam);
            limits.ptMinTrackSize = {520, 350};
            return 0;
        }
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            BeginPaint(window_, &paint);
            EndPaint(window_, &paint);
            redraw_ = true;
            return 0;
        }
        case WM_SIZE:
            redraw_ = true;
            return 0;
        case WM_COMMAND:
            command_ = LOWORD(wparam);
            return 0;
        case WM_KEYDOWN:
            if (wparam < pressed_.size() && !(lparam & (1LL << 30))) {
                pressed_[wparam] = true;
            }
            return 0;
        case WM_RBUTTONDOWN:
            looking_ = true;
            mouse_ = {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            SetCapture(window_);
            return 0;
        case WM_MOUSEMOVE:
            if (looking_) {
                const POINT current{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
                mouse_delta_.x += current.x - mouse_.x;
                mouse_delta_.y += current.y - mouse_.y;
                mouse_ = current;
            }
            return 0;
        case WM_RBUTTONUP:
            looking_ = false;
            ReleaseCapture();
            return 0;
        case WM_CAPTURECHANGED:
            looking_ = false;
            return 0;
        default:
            return DefWindowProcW(window_, message, wparam, lparam);
    }
}

} // namespace tajs::platform
