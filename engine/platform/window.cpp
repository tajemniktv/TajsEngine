#include "engine/platform/window.h"
#include "engine/platform/native_prompt.h"
#include <shellapi.h>
#include "engine/core/log.h"
#include "engine/platform/message_timer.h"
#include "engine/platform/wic_apartment.h"
#include "engine/platform/window_appearance.h"

#include <commdlg.h>
#include <dwmapi.h>
#include <hidusage.h>
#include <imm.h>
#include <shobjidl.h>
#include <windows.ui.viewmanagement.h>
#include <windowsx.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace tajs::platform {
bool confirm_native(HWND owner, std::wstring const& title, std::wstring const& message) {
    auto const result = MessageBoxW(owner, message.c_str(), title.c_str(), MB_YESNO | MB_ICONWARNING | MB_TASKMODAL | MB_DEFBUTTON2);
    if (!result)
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "Open native confirmation");
    return result == IDYES;
}

namespace {
std::filesystem::path pick_file(HWND owner, bool save, wchar_t const* filter, wchar_t const* extension, std::wstring const& filename);
constexpr auto class_name = L"TajsEngineEditor";
constexpr auto native_scene_filter = L"TajsEngine Scene (*.tscene)\0*.tscene\0";
constexpr auto native_project_filter = L"TajsEngine project (*.tproject)\0*.tproject\0";
constexpr auto open_filter = L"TajsEngine files and models\0*.tproject;*.tscene;*.gltf;*.glb;*.obj;*.fbx;*.blend;*.pbrt\0"
                             L"TajsEngine projects\0*.tproject\0"
                             L"TajsEngine Scenes\0*.tscene\0"
                             L"Models (*.gltf;*.glb;*.obj;*.fbx;*.blend;*.pbrt)\0*.gltf;*.glb;*.obj;*.fbx;*.blend;*.pbrt\0";
constexpr auto capture_filter = L"PNG image (*.png)\0*.png\0";
constexpr auto heightmap_filter =
    L"Heightmaps (*.png, *.tif, *.tiff, *.pfm, *.hdr, *.exr, *.jpg, *.tga)\0*.png;*.tif;*.tiff;*.pfm;*.hdr;*.exr;*.jpg;*.jpeg;*.tga\0";
constexpr COMDLG_FILTERSPEC asset_source_filters[]{
    {L"Supported source files",
     L"*.gltf;*.glb;*.obj;*.fbx;*.blend;*.pbrt;*.png;*.jpg;*.jpeg;*.tga;*.dds;*.webp;*.ktx2;*.exr;*.hdr;*.pfm;*.tif;*.tiff;*.bmp"},
    {L"Model sources", L"*.gltf;*.glb;*.obj;*.fbx;*.blend;*.pbrt"},
    {L"Image sources", L"*.png;*.jpg;*.jpeg;*.tga;*.dds;*.webp;*.ktx2;*.exr;*.hdr;*.pfm;*.tif;*.tiff;*.bmp"},
};

bool acquire_pointer_capture(HWND window) {
    // SetCapture returns the previous target. GetCapture confirms the new target.
    static_cast<void>(SetCapture(window));
    return GetCapture() == window;
}

void release_pointer_capture(HWND window) {
    if (window != nullptr && GetCapture() == window && ReleaseCapture() == FALSE) {
        log_format(core::LogLevel::Debug, "window", "Pointer capture release failed (error {})", GetLastError());
    }
}

DWORD set_window_long(HWND window, int const index, LONG_PTR const value) {
    SetLastError(ERROR_SUCCESS);
    return SetWindowLongPtrW(window, index, value) == 0 ? GetLastError() : ERROR_SUCCESS;
}

void destroy_menu(HMENU menu) noexcept {
    if (menu != nullptr && DestroyMenu(menu) == FALSE) {
        log_format(core::LogLevel::Debug, "window", "Could not destroy the unattached window menu");
    }
}

void destroy_shortcuts(HACCEL shortcuts) noexcept {
    if (shortcuts != nullptr && DestroyAcceleratorTable(shortcuts) == FALSE) {
        log_format(core::LogLevel::Debug, "window", "Could not destroy the window shortcut table");
    }
}

POINT raw_mouse_position(RAWMOUSE const& mouse) {
    bool const virtual_desktop = (static_cast<unsigned>(mouse.usFlags) & static_cast<unsigned>(MOUSE_VIRTUAL_DESKTOP)) != 0U;
    int const  width = GetSystemMetrics(virtual_desktop ? SM_CXVIRTUALSCREEN : SM_CXSCREEN);
    int const  height = GetSystemMetrics(virtual_desktop ? SM_CYVIRTUALSCREEN : SM_CYSCREEN);
    int const  x = virtual_desktop ? GetSystemMetrics(SM_XVIRTUALSCREEN) : 0;
    int const  y = virtual_desktop ? GetSystemMetrics(SM_YVIRTUALSCREEN) : 0;
    return {.x = x + MulDiv(mouse.lLastX, std::max(0, width - 1), 65535), .y = y + MulDiv(mouse.lLastY, std::max(0, height - 1), 65535)};
}

using ABI::Windows::Foundation::ITypedEventHandler;
using ABI::Windows::UI::ViewManagement::IUISettings;
using ABI::Windows::UI::ViewManagement::IUISettings2;
using ABI::Windows::UI::ViewManagement::UISettings;

class TextScaleWatcher {
public:
    static TextScaleWatcher& instance() {
        static TextScaleWatcher watcher;
        return watcher;
    }

    void subscribe(HWND hwnd) {
        if (!hwnd) {
            return;
        }
        std::scoped_lock const lock(mutex_);
        if (windows_.empty()) {
            start_locked();
        }
        if (std::ranges::find(windows_, hwnd) == windows_.end()) {
            windows_.push_back(hwnd);
        }
    }

    void unsubscribe(HWND hwnd) noexcept {
        if (!hwnd) {
            return;
        }
        std::scoped_lock const lock(mutex_);
        std::erase(windows_, hwnd);
        if (windows_.empty()) {
            stop_locked();
        }
    }

    [[nodiscard]] float scale() noexcept {
        {
            std::scoped_lock const lock(mutex_);
            if (!initialized_) {
                query_once_locked();
            }
        }
        return scale_.load(std::memory_order_acquire);
    }

    [[nodiscard]] bool available() noexcept {
        {
            std::scoped_lock const lock(mutex_);
            if (!initialized_) {
                query_once_locked();
            }
        }
        return available_.load(std::memory_order_acquire);
    }

    void on_changed() noexcept {
        std::vector<HWND> targets;
        {
            std::scoped_lock const lock(mutex_);
            if (settings_) {
                double factor = 1.0;
                if (SUCCEEDED(settings_->get_TextScaleFactor(&factor)) && std::isfinite(factor) && factor > 0.0) {
                    scale_.store(static_cast<float>(factor), std::memory_order_release);
                }
            }
            targets = windows_;
        }
        for (HWND const target : targets) {
            static_cast<void>(PostMessageW(target, Window::text_scale_message, 0U, 0));
        }
    }

private:
    using HandlerInterface = ITypedEventHandler<UISettings*, IInspectable*>;

    struct Handler final : HandlerInterface {
        explicit Handler(TextScaleWatcher& owner) noexcept : owner_(owner) {}

        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) noexcept override {
            if (!result) {
                return E_POINTER;
            }
            *result = nullptr;
            if (iid == __uuidof(IUnknown) || iid == __uuidof(IAgileObject) || iid == __uuidof(HandlerInterface)) {
                *result = static_cast<HandlerInterface*>(this);
                AddRef();
                return S_OK;
            }
            return E_NOINTERFACE;
        }
        ULONG STDMETHODCALLTYPE AddRef() noexcept override { return ++refs_; }
        ULONG STDMETHODCALLTYPE Release() noexcept override {
            auto const remaining = --refs_;
            if (remaining == 0U) {
                delete this;
            }
            return remaining;
        }
        HRESULT STDMETHODCALLTYPE Invoke(IUISettings*, IInspectable*) noexcept override {
            owner_.on_changed();
            return S_OK;
        }

    private:
        TextScaleWatcher&  owner_;
        std::atomic<ULONG> refs_{1U};
    };

    Microsoft::WRL::ComPtr<IUISettings2> activate_settings() noexcept {
        HMODULE const combase = GetModuleHandleW(L"combase.dll") ? GetModuleHandleW(L"combase.dll") : LoadLibraryW(L"combase.dll");
        if (!combase) {
            return {};
        }
        using RoInitializeFn = HRESULT(WINAPI*)(int);
        using WindowsCreateStringReferenceFn = HRESULT(WINAPI*)(PCWSTR, UINT32, HSTRING_HEADER*, HSTRING*);
        using RoActivateInstanceFn = HRESULT(WINAPI*)(HSTRING, IInspectable**);

        auto const ro_init = reinterpret_cast<RoInitializeFn>(GetProcAddress(combase, "RoInitialize"));
        auto const make_ref = reinterpret_cast<WindowsCreateStringReferenceFn>(GetProcAddress(combase, "WindowsCreateStringReference"));
        auto const activate = reinterpret_cast<RoActivateInstanceFn>(GetProcAddress(combase, "RoActivateInstance"));
        if (!make_ref || !activate) {
            return {};
        }
        if (ro_init) {
            HRESULT const init_hr = ro_init(1 /* RO_INIT_MULTITHREADED */);
            if (FAILED(init_hr) && init_hr != RPC_E_CHANGED_MODE) {
                return {};
            }
        }
        constexpr wchar_t class_id[] = L"Windows.UI.ViewManagement.UISettings";
        HSTRING_HEADER    header{};
        HSTRING           name = nullptr;
        if (FAILED(make_ref(class_id, static_cast<UINT32>(std::size(class_id) - 1ULL), &header, &name))) {
            return {};
        }
        Microsoft::WRL::ComPtr<IInspectable> inspectable;
        if (FAILED(activate(name, inspectable.GetAddressOf())) || !inspectable) {
            return {};
        }
        Microsoft::WRL::ComPtr<IUISettings2> ui_settings;
        if (FAILED(inspectable.As(&ui_settings))) {
            return {};
        }
        return ui_settings;
    }

    void query_once_locked() noexcept {
        initialized_ = true;
        auto const settings = settings_ ? settings_ : activate_settings();
        if (!settings) {
            available_.store(false, std::memory_order_release);
            scale_.store(1.F, std::memory_order_release);
            return;
        }
        double factor = 1.0;
        if (SUCCEEDED(settings->get_TextScaleFactor(&factor)) && std::isfinite(factor) && factor > 0.0) {
            scale_.store(static_cast<float>(factor), std::memory_order_release);
            available_.store(true, std::memory_order_release);
        } else {
            scale_.store(1.F, std::memory_order_release);
            available_.store(false, std::memory_order_release);
        }
    }

    void start_locked() noexcept {
        initialized_ = true;
        settings_ = activate_settings();
        if (!settings_) {
            available_.store(false, std::memory_order_release);
            scale_.store(1.F, std::memory_order_release);
            return;
        }
        double factor = 1.0;
        if (SUCCEEDED(settings_->get_TextScaleFactor(&factor)) && std::isfinite(factor) && factor > 0.0) {
            scale_.store(static_cast<float>(factor), std::memory_order_release);
            available_.store(true, std::memory_order_release);
        }
        Microsoft::WRL::ComPtr<HandlerInterface> handler;
        handler.Attach(new (std::nothrow) Handler(*this));
        if (handler && SUCCEEDED(settings_->add_TextScaleFactorChanged(handler.Get(), &token_))) {
            subscribed_ = true;
        }
    }

    void stop_locked() noexcept {
        if (subscribed_ && settings_) {
            static_cast<void>(settings_->remove_TextScaleFactorChanged(token_));
        }
        subscribed_ = false;
        token_ = {};
        settings_.Reset();
    }

    std::mutex                           mutex_;
    std::vector<HWND>                    windows_;
    Microsoft::WRL::ComPtr<IUISettings2> settings_;
    EventRegistrationToken               token_{};
    bool                                 subscribed_ = false;
    bool                                 initialized_ = false;
    std::atomic<float>                   scale_{1.F};
    std::atomic<bool>                    available_{false};
};
}

Window::Window(HMENU menu, HWND const owner, std::optional<SIZE> initial_client_pixels, Style frame) : tool_window_(owner != nullptr) {
    auto const      instance = GetModuleHandleW(nullptr);
    WNDCLASSW const window_class{.style = static_cast<UINT>(CS_DBLCLKS),
                                 .lpfnWndProc = procedure,
                                 .cbClsExtra = 0,
                                 .cbWndExtra = 0,
                                 .hInstance = instance,
                                 .hIcon = nullptr,
                                 .hCursor = LoadCursorW(nullptr, IDC_ARROW),
                                 .hbrBackground = nullptr,
                                 .lpszMenuName = nullptr,
                                 .lpszClassName = class_name};
    if (RegisterClassW(&window_class) == 0U) {
        auto const error = GetLastError();
        if (error != ERROR_CLASS_ALREADY_EXISTS) {
            destroy_menu(menu);
            throw std::system_error(static_cast<int>(error), std::system_category(), "Could not register the viewer window");
        }
    }
    DWORD const style = (frame == Style::Borderless ? WS_POPUP : WS_OVERLAPPEDWINDOW) | WS_CLIPCHILDREN;
    auto const  client = initial_client_pixels.value_or(tool_window_ ? SIZE{970, 700} : SIZE{1440, 840});
    RECT        desired{.left = 0, .top = 0, .right = client.cx, .bottom = client.cy};
    if (AdjustWindowRect(&desired, style, menu != nullptr ? TRUE : FALSE) == FALSE) {
        auto const error = GetLastError();
        destroy_menu(menu);
        throw std::system_error(static_cast<int>(error), std::system_category(), "Could not size the viewer window");
    }
    window_ = CreateWindowExW(tool_window_ ? WS_EX_TOOLWINDOW : 0U, class_name, L"TajsEngine", style,
                              frame == Style::Borderless ? 0 : CW_USEDEFAULT, frame == Style::Borderless ? 0 : CW_USEDEFAULT,
                              desired.right - desired.left, desired.bottom - desired.top, owner, menu, instance, this);
    if (window_ == nullptr) {
        auto const error = GetLastError();
        destroy_menu(menu);
        throw std::system_error(static_cast<int>(error), std::system_category(), "Could not create the viewer window");
    }
    constexpr BOOL  dark_title = TRUE;
    constexpr DWORD attr_size{sizeof(dark_title)};
    if (auto const result = DwmSetWindowAttribute(window_, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark_title, attr_size); FAILED(result)) {
        log_format(core::LogLevel::Debug, "window", "Dark title bar unavailable (HRESULT 0x{:08X})", static_cast<DWORD>(result));
    }
    TextScaleWatcher::instance().subscribe(window_);
}

Window::~Window() {
    TextScaleWatcher::instance().unsubscribe(window_);
    handler_ = {};
    ui_input_ = {};
    scene_hit_ = {};
    caption_ = {};
    destroy_shortcuts(shortcuts_);
    if (window_ != nullptr && DestroyWindow(window_) == FALSE) {
        log_format(core::LogLevel::Debug, "window", "Window destruction failed (error {})", GetLastError());
    }
}

void Window::show(bool const activate) const {
    if (!activate) {
        auto const style = GetWindowLongPtrW(window_, GWL_EXSTYLE);
        if (auto const error = set_window_long(window_, GWL_EXSTYLE, style | WS_EX_NOACTIVATE); error != ERROR_SUCCESS) {
            throw std::system_error(static_cast<int>(error), std::system_category(), "Could not set the viewer window activation style");
        }
    }
    static_cast<void>(ShowWindow(window_, activate ? SW_SHOW : SW_SHOWNOACTIVATE));
    if (activate) {
        static_cast<void>(SetFocus(window_));
    }
}

void Window::hide() const { ShowWindow(window_, SW_HIDE); }

void Window::set_enabled(bool enabled) const { EnableWindow(window_, enabled ? TRUE : FALSE); }

void Window::set_handler(Handler handler) { handler_ = std::move(handler); }

void Window::set_move_completed(MoveCompleted callback) { move_completed_ = std::move(callback); }

void Window::set_move_preview(MovePreview callback) { move_preview_ = std::move(callback); }

void Window::set_bounds_completed(std::function<void()> callback) { bounds_completed_ = std::move(callback); }

std::optional<core::Rect> Window::bounds() const {
    RECT rectangle{};
    if (IsIconic(window_) || IsZoomed(window_) || !GetWindowRect(window_, &rectangle)) {
        return std::nullopt;
    }
    return core::Rect{static_cast<float>(rectangle.left), static_cast<float>(rectangle.top),
                      static_cast<float>(rectangle.right - rectangle.left), static_cast<float>(rectangle.bottom - rectangle.top)};
}

void Window::restore_bounds(core::Rect rectangle) const {
    if (rectangle.empty()) {
        return;
    }
    RECT const  requested{std::lround(rectangle.x), std::lround(rectangle.y), std::lround(rectangle.right()),
                          std::lround(rectangle.bottom())};
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    if (!GetMonitorInfoW(MonitorFromRect(&requested, MONITOR_DEFAULTTONEAREST), &monitor)) {
        return;
    }
    auto const& work = monitor.rcWork;
    auto const  width = std::clamp(requested.right - requested.left, std::min(300L, work.right - work.left), work.right - work.left);
    auto const  height = std::clamp(requested.bottom - requested.top, std::min(180L, work.bottom - work.top), work.bottom - work.top);
    auto const  left = std::clamp(requested.left, work.left, work.right - width);
    auto const  top = std::clamp(requested.top, work.top, work.bottom - height);
    SetWindowPos(window_, nullptr, left, top, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
}

void Window::place_near(core::Point screen) const {
    POINT const cursor{std::lround(screen.x), std::lround(screen.y)};
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    RECT bounds{};
    if (!GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST), &monitor) || !GetWindowRect(window_, &bounds)) {
        return;
    }
    auto const& work = monitor.rcWork;
    auto const  width = std::min(bounds.right - bounds.left, work.right - work.left);
    auto const  height = std::min(bounds.bottom - bounds.top, work.bottom - work.top);
    auto const  left = std::clamp(cursor.x - 24, work.left, work.right - width);
    auto const  top = std::clamp(cursor.y - 16, work.top, work.bottom - height);
    SetWindowPos(window_, nullptr, left, top, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
}

void Window::center_compact(SIZE client_dips, bool close_button) const {
    auto style = static_cast<DWORD>(GetWindowLongPtrW(window_, GWL_STYLE)) & ~(WS_THICKFRAME | WS_MAXIMIZEBOX | WS_MINIMIZEBOX);
    if (!close_button) {
        style &= ~WS_SYSMENU;
    }
    if (auto const error = set_window_long(window_, GWL_STYLE, style); error != ERROR_SUCCESS) {
        throw std::system_error(static_cast<int>(error), std::system_category(), "Could not set the compact window style");
    }

    auto const  dpi = GetDpiForWindow(window_);
    RECT        bounds{0, 0, MulDiv(client_dips.cx, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI),
                       MulDiv(client_dips.cy, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI)};
    auto const  extended = static_cast<DWORD>(GetWindowLongPtrW(window_, GWL_EXSTYLE));
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    if ((!caption_ && !AdjustWindowRectExForDpi(&bounds, style, FALSE, extended, dpi)) ||
        !GetMonitorInfoW(MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST), &monitor)) {
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "Could not size the compact window");
    }
    auto const& work = monitor.rcWork;
    auto const  width = std::min(bounds.right - bounds.left, work.right - work.left);
    auto const  height = std::min(bounds.bottom - bounds.top, work.bottom - work.top);
    if (!SetWindowPos(window_, nullptr, work.left + (work.right - work.left - width) / 2, work.top + (work.bottom - work.top - height) / 2,
                      width, height, SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED)) {
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "Could not center the compact window");
    }
}

std::optional<core::Point> Window::screen_point(core::Point dip) const {
    auto const dpi = dpi_scale();
    POINT      point{std::lround(dip.x * dpi), std::lround(dip.y * dpi)};
    if (!ClientToScreen(window_, &point)) {
        return std::nullopt;
    }
    return core::Point{static_cast<float>(point.x), static_cast<float>(point.y)};
}

std::optional<core::Point> Window::client_point(core::Point screen) const {
    POINT point{std::lround(screen.x), std::lround(screen.y)};
    RECT  client{};
    if (!IsWindowVisible(window_) || IsIconic(window_) || !ScreenToClient(window_, &point) || !GetClientRect(window_, &client) ||
        !PtInRect(&client, point)) {
        return std::nullopt;
    }
    auto const dpi = dpi_scale();
    return core::Point{static_cast<float>(point.x) / dpi, static_cast<float>(point.y) / dpi};
}

void Window::use_client_caption(CaptionQuery query, COLORREF border) {
    auto const style = GetWindowLongPtrW(window_, GWL_STYLE);
    if (auto const error = set_window_long(window_, GWL_STYLE, style & ~WS_CAPTION); error != ERROR_SUCCESS) {
        throw std::system_error(static_cast<int>(error), std::system_category(), "Could not set the viewer window caption style");
    }
    caption_ = std::move(query);
    // Cut corners leave the extreme visible-window coordinates outside input.
    constexpr DWM_WINDOW_CORNER_PREFERENCE corners = DWMWCP_DONOTROUND;
    constexpr DWORD                        attr_size{sizeof(corners)};
    if (auto const result = DwmSetWindowAttribute(window_, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, attr_size); FAILED(result)) {
        log_format(core::LogLevel::Debug, "window", "Window corner preference unavailable (HRESULT 0x{:08X})", static_cast<DWORD>(result));
    }
    if (auto const result = DwmSetWindowAttribute(window_, DWMWA_BORDER_COLOR, &border, sizeof(border)); FAILED(result)) {
        log_format(core::LogLevel::Debug, "window", "Window border color unavailable (HRESULT 0x{:08X})", static_cast<DWORD>(result));
    }
    constexpr UINT flags{SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED};
    if (SetWindowPos(window_, nullptr, 0, 0, 0, 0, flags) == FALSE) {
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "Could not refresh the viewer window frame");
    }
}

void Window::set_ui_input(UiHandler input, PointTest scene_hit, CaretQuery caret) {
    ui_input_ = std::move(input);
    scene_hit_ = std::move(scene_hit);
    caret_ = std::move(caret);
}

void Window::set_ui_capture(bool const capture) {
    if (capture == ui_capture_) {
        return;
    }
    if (capture && GetForegroundWindow() == window_ && !acquire_pointer_capture(window_)) {
        // The UI already began the interaction. Cancel it if Windows cannot route the release.
        if (ui_input_) {
            static_cast<void>(ui_input_({.type = core::InputType::PointerCancel, .position = {}}));
        }
        return;
    }
    ui_capture_ = capture;
    if (!capture && !looking_ && !dragging_) {
        release_pointer_capture(window_);
    }
}

void Window::set_shortcuts(std::span<ACCEL> shortcuts) {
    if (!std::in_range<int>(shortcuts.size())) {
        throw std::length_error("Too many window shortcuts.");
    }
    HACCEL next = nullptr;
    if (!shortcuts.empty()) {
        next = CreateAcceleratorTableW(shortcuts.data(), static_cast<int>(shortcuts.size()));
        if (next == nullptr) {
            throw std::runtime_error("Could not create the window shortcut table.");
        }
    }
    destroy_shortcuts(std::exchange(shortcuts_, next));
}

void Window::set_ui_cursor(core::Cursor cursor) {
    ui_cursor_ = cursor;
    wchar_t const* resource = IDC_ARROW;
    switch (cursor) {
        case core::Cursor::Arrow:
            break;
        case core::Cursor::Text:
            resource = IDC_IBEAM;
            break;
        case core::Cursor::Hand:
        case core::Cursor::DropAllowed:
            resource = IDC_HAND;
            break;
        case core::Cursor::ResizeHorizontal:
            resource = IDC_SIZEWE;
            break;
        case core::Cursor::ResizeVertical:
            resource = IDC_SIZENS;
            break;
        case core::Cursor::Grab:
            resource = IDC_SIZEALL;
            break;
        case core::Cursor::DropDenied:
            resource = IDC_NO;
            break;
    }
    if (!looking_ && !dragging_) {
        SetCursor(LoadCursorW(nullptr, resource));
    }
}

bool Window::poll(bool const preserve_quit) const {
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0U, 0U, PM_REMOVE) != FALSE) {
        if (message.message == WM_QUIT) {
            if (preserve_quit) {
                PostQuitMessage(static_cast<int>(message.wParam));
            }
            return false;
        }
        auto const* target = this;
        if (auto const root = message.hwnd != nullptr ? GetAncestor(message.hwnd, GA_ROOT) : nullptr;
            root != nullptr && root != window_ && GetWindow(root, GW_OWNER) == window_) {
            wchar_t name[32]{};
            if (GetClassNameW(root, name, static_cast<int>(std::size(name))) > 0 && std::wstring_view(name) == class_name) {
                target = reinterpret_cast<Window const*>(GetWindowLongPtrW(root, GWLP_USERDATA));
            } else {
                target = nullptr;
                if (IsDialogMessageW(root, &message) != FALSE) {
                    continue;
                }
            }
        }
        if (target && target->shortcuts_ && !target->ime_composing_ &&
            TranslateAcceleratorW(target->window_, target->shortcuts_, &message) != 0) {
            continue;
        }
        static_cast<void>(TranslateMessage(&message));
        static_cast<void>(DispatchMessageW(&message));
    }
    return true;
}

bool Window::take_key(unsigned key, bool shifted) {
    auto& keys = pressed_[shifted];
    return key < keys.size() && std::exchange(keys[key], false);
}

bool Window::take_redraw() { return std::exchange(redraw_, false); }

bool Window::take_font_changed() noexcept { return std::exchange(font_changed_, false); }

bool Window::take_text_scale_changed() noexcept { return std::exchange(text_scale_changed_, false); }

void Window::refresh_ime_candidate() const {
    if (!ime_composing_ || !window_ || !caret_) {
        return;
    }
    auto const caret = caret_();
    if (!caret) {
        return;
    }
    HIMC const context = ImmGetContext(window_);
    if (!context) {
        return;
    }
    float const   scale = dpi_scale();
    POINT const   insertion{.x = std::lround(caret->x * scale), .y = std::lround(caret->bottom() * scale)};
    CANDIDATEFORM candidate{
        .dwIndex = 0U,
        .dwStyle = CFS_EXCLUDE,
        .ptCurrentPos = insertion,
        .rcArea = {.left = insertion.x, .top = std::lround(caret->y * scale), .right = insertion.x + 1, .bottom = insertion.y}};
    static_cast<void>(ImmSetCandidateWindow(context, &candidate));
    static_cast<void>(ImmReleaseContext(window_, context));
}

float Window::system_text_scale() noexcept { return TextScaleWatcher::instance().scale(); }

bool Window::system_text_scale_available() noexcept { return TextScaleWatcher::instance().available(); }

bool Window::down(int const key) const {
    return scene_focused_ && GetForegroundWindow() == window_ && GetFocus() == window_ && scene_key_down(key);
}

bool Window::scene_key_down(int const key) const {
    auto const index = static_cast<unsigned>(key);
    return index < held_at_reset_.size() && !(held_at_reset_[index] & 0x80) && GetKeyState(key) < 0;
}

POINT Window::take_mouse_delta() { return std::exchange(mouse_delta_, POINT{}); }

std::vector<PointerEvent> Window::take_pointer_events() { return std::exchange(pointer_events_, {}); }

SIZE Window::viewport_size() const {
    return {.cx = scene_region_.right - scene_region_.left, .cy = scene_region_.bottom - scene_region_.top};
}

SIZE Window::client_size() const {
    RECT rect{};
    if (IsIconic(window_) != FALSE || GetClientRect(window_, &rect) == FALSE) {
        return {};
    }
    return {.cx = rect.right, .cy = rect.bottom};
}

bool Window::presentable() const { return IsWindowVisible(window_) != FALSE && IsIconic(window_) == FALSE; }

HWND Window::presentable_foreground() {
    auto const window = GetForegroundWindow();
    return window && IsWindowVisible(window) && !IsIconic(window) ? window : nullptr;
}

float Window::dpi_scale() const {
    auto const dpi = GetDpiForWindow(window_);
    return dpi != 0U ? static_cast<float>(dpi) / static_cast<float>(USER_DEFAULT_SCREEN_DPI) : 1.0f;
}

void Window::title(std::wstring const& text) const {
    if (SetWindowTextW(window_, text.c_str()) == FALSE) {
        log_format(core::LogLevel::Debug, "window", "Window title update failed (error {})", GetLastError());
    }
}

std::filesystem::path Window::select_document_file() const { return file_dialog(false, open_filter, nullptr, {}); }

std::vector<std::filesystem::path> Window::select_asset_sources(bool multiple) const {
    WicApartment const                      apartment{"Could not initialize COM for the source picker."};
    Microsoft::WRL::ComPtr<IFileOpenDialog> dialog;
    FILEOPENDIALOGOPTIONS                   options{};
    if (FAILED(CoCreateInstance(__uuidof(FileOpenDialog), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))) ||
        FAILED(dialog->GetOptions(&options)) ||
        FAILED(dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_NOCHANGEDIR |
                                  (multiple ? FOS_ALLOWMULTISELECT : 0U))) ||
        FAILED(dialog->SetFileTypes(static_cast<UINT>(std::size(asset_source_filters)), asset_source_filters))) {
        throw std::runtime_error("Could not open the source picker.");
    }
    auto const result = dialog->Show(window_);
    if (result == HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
        return {};
    }
    Microsoft::WRL::ComPtr<IShellItemArray> selected;
    DWORD                                   count{};
    if (FAILED(result) || FAILED(dialog->GetResults(&selected)) || FAILED(selected->GetCount(&count))) {
        throw std::runtime_error("Could not read the selected sources.");
    }
    std::vector<std::filesystem::path> paths;
    paths.reserve(count);
    for (DWORD i = 0; i < count; ++i) {
        Microsoft::WRL::ComPtr<IShellItem> item;
        PWSTR                              path = nullptr;
        if (FAILED(selected->GetItemAt(i, &item)) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
            throw std::runtime_error("Could not read a selected source path.");
        }
        std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> const owned(path, CoTaskMemFree);
        paths.emplace_back(owned.get());
    }
    return paths;
}

std::filesystem::path Window::select_folder(std::filesystem::path const& initial) const {
    WicApartment const                      apartment{"Could not initialize COM for the folder picker."};
    Microsoft::WRL::ComPtr<IFileOpenDialog> dialog;
    FILEOPENDIALOGOPTIONS                   options{};
    if (FAILED(CoCreateInstance(__uuidof(FileOpenDialog), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))) ||
        FAILED(dialog->GetOptions(&options)) || FAILED(dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM))) {
        throw std::runtime_error("Could not open the folder picker.");
    }
    if (!initial.empty()) {
        Microsoft::WRL::ComPtr<IShellItem> folder;
        if (SUCCEEDED(SHCreateItemFromParsingName(initial.c_str(), nullptr, IID_PPV_ARGS(&folder)))) {
            static_cast<void>(dialog->SetFolder(folder.Get()));
        }
    }
    auto const result = dialog->Show(window_);
    if (result == HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
        return {};
    }
    Microsoft::WRL::ComPtr<IShellItem> selected;
    PWSTR                              path = nullptr;
    if (FAILED(result) || FAILED(dialog->GetResult(&selected)) || FAILED(selected->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
        throw std::runtime_error("Could not read the selected folder.");
    }
    std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> const owned(path, CoTaskMemFree);
    return owned.get();
}

std::filesystem::path Window::select_heightmap() const { return file_dialog(false, heightmap_filter, nullptr, {}); }
std::filesystem::path Window::select_exr_destination(std::wstring const& filename) const {
    return file_dialog(true, L"OpenEXR image (*.exr)\0*.exr\0", L"exr", filename);
}

void Window::wait_for_events(DWORD const timeout) { wait_for_window_messages(timeout); }

std::filesystem::path Window::select_scene_destination(std::wstring const& filename) const {
    return file_dialog(true, native_scene_filter, L"tscene", filename);
}

std::filesystem::path Window::select_project_destination(std::wstring const& filename) const {
    return select_project_descriptor(window_, true, filename);
}

std::filesystem::path Window::select_capture(std::wstring const& filename) const {
    return file_dialog(true, capture_filter, L"png", filename);
}

void Window::open_document(std::filesystem::path const& path) const {
    auto const result = ShellExecuteW(window_, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(result) <= 32) {
        throw std::runtime_error("Windows could not open the selected document.");
    }
}

void Window::set_file_drop_handler(FileDrop handler) {
    file_drop_ = std::move(handler);
    DragAcceptFiles(window_, file_drop_ ? TRUE : FALSE);
}

std::filesystem::path Window::file_dialog(bool const save, wchar_t const* filter, wchar_t const* extension,
                                          std::wstring const& filename) const {
    return pick_file(window_, save, filter, extension, filename);
}

std::filesystem::path select_project_descriptor(HWND owner, bool save, std::wstring const& filename) {
    return pick_file(owner, save, native_project_filter, L"tproject", filename);
}

namespace {
std::filesystem::path pick_file(HWND owner, bool save, wchar_t const* filter, wchar_t const* extension, std::wstring const& filename) {
    std::array<wchar_t, 32'768U> buffer{};
    static_cast<void>(std::copy_n(filename.begin(), std::min(filename.size(), buffer.size() - 1U), buffer.begin()));
    OPENFILENAMEW options{};
    options.lStructSize = static_cast<DWORD>(sizeof(options));
    options.hwndOwner = owner;
    options.lpstrFilter = filter;
    options.nFilterIndex = 1U;
    options.lpstrFile = buffer.data();
    options.nMaxFile = static_cast<DWORD>(buffer.size());
    options.lpstrDefExt = extension;
    options.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST | (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    if ((save ? GetSaveFileNameW(&options) : GetOpenFileNameW(&options)) != FALSE) {
        return buffer.data();
    }
    if (auto const error = CommDlgExtendedError(); error != 0U) {
        log_format(core::LogLevel::Error, "window", "File picker failed (error 0x{:08X})", error);
        throw std::runtime_error("Could not open the file picker.");
    }
    return {};
}
} // namespace

LRESULT CALLBACK Window::procedure(HWND hwnd, UINT const message, WPARAM const wparam, LPARAM const lparam) {
    if (message == WM_NCCREATE) {
        auto* window = static_cast<Window*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
        if (window == nullptr || set_window_long(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(window)) != ERROR_SUCCESS) {
            return FALSE;
        }
        window->window_ = hwnd;
        if (SetPropW(hwnd, native_appearance_property, hwnd) == FALSE) {
            log_format(core::LogLevel::Debug, "window", "Native appearance marker unavailable (error {})", GetLastError());
        }
    }
    auto* window = reinterpret_cast<Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    return window != nullptr ? window->on_message(message, wparam, lparam) : DefWindowProcW(hwnd, message, wparam, lparam);
}

LRESULT Window::frame_hit_test(POINT screen) const {
    RECT bounds{};
    if (!ScreenToClient(window_, &screen) || !GetClientRect(window_, &bounds) || !PtInRect(&bounds, screen)) {
        return HTNOWHERE;
    }
    auto const hit = caption_(screen);
    if (hit == CaptionHit::Maximize) {
        return HTMAXBUTTON;
    }
    if (hit == CaptionHit::Client) {
        return HTCLIENT;
    }
    if (!IsZoomed(window_) && (GetWindowLongPtrW(window_, GWL_STYLE) & WS_THICKFRAME) != 0) {
        auto const dpi = GetDpiForWindow(window_);
        auto const pad = GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
        auto const x = GetSystemMetricsForDpi(SM_CXSIZEFRAME, dpi) + pad;
        auto const y = GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) + pad;
        bool const left = screen.x < x;
        bool const right = screen.x >= bounds.right - x;
        if (screen.y < y) {
            return left ? HTTOPLEFT : right ? HTTOPRIGHT : HTTOP;
        }
        if (screen.y >= bounds.bottom - y) {
            return left ? HTBOTTOMLEFT : right ? HTBOTTOMRIGHT : HTBOTTOM;
        }
        if (left || right) {
            return left ? HTLEFT : HTRIGHT;
        }
    }
    return hit == CaptionHit::Drag ? HTCAPTION : HTCLIENT;
}

LRESULT Window::on_message(UINT const message, WPARAM const wparam, LPARAM const lparam) {
    if (caption_ && message == WM_NCCALCSIZE) {
        // The caption buttons reach the edge of the HWND's client area.
        // Retain the resize style for the shell and supply the hit tests here.
        return 0;
    }
    if (caption_ && message == WM_NCHITTEST) {
        return frame_hit_test({.x = GET_X_LPARAM(lparam), .y = GET_Y_LPARAM(lparam)});
    }
    if (caption_ && wparam == HTMAXBUTTON &&
        (message == WM_NCMOUSEMOVE || message == WM_NCLBUTTONDOWN || message == WM_NCLBUTTONUP || message == WM_NCLBUTTONDBLCLK)) {
        POINT point{.x = GET_X_LPARAM(lparam), .y = GET_Y_LPARAM(lparam)};
        if (ScreenToClient(window_, &point) == FALSE) {
            return DefWindowProcW(window_, message, wparam, lparam);
        }
        auto const client_point = MAKELPARAM(point.x, point.y);
        if (message == WM_NCMOUSEMOVE) {
            static_cast<void>(input_message(WM_MOUSEMOVE, 0U, client_point));
            // Windows tracks the nonclient maximize hit to show Snap Layouts.
            return DefWindowProcW(window_, message, wparam, lparam);
        }
        UINT const   client_message = message == WM_NCLBUTTONUP ? WM_LBUTTONUP : WM_LBUTTONDOWN;
        WPARAM const button = message == WM_NCLBUTTONUP ? 0U : static_cast<WPARAM>(MK_LBUTTON);
        static_cast<void>(input_message(client_message, button, client_point));
        return 0;
    }
    if (caption_ && message == WM_NCMOUSELEAVE && ui_input_) {
        static_cast<void>(ui_input_({.type = core::InputType::PointerLeave, .position = {}}));
    }
    if (handler_) {
        if (auto const result = handler_(message, wparam, lparam)) {
            return *result;
        }
    }
    if (auto const result = input_message(message, wparam, lparam)) {
        return *result;
    }
    switch (message) {
        case WM_ENTERSIZEMOVE:
            moving_window_ = false;
            if (move_completed_) {
                GetWindowRect(window_, &move_start_);
            }
            return 0;
        case WM_MOVING: {
            moving_window_ = move_completed_ || move_preview_;
            POINT screen{};
            if (move_preview_ && GetCursorPos(&screen)) {
                move_preview_(core::Point{static_cast<float>(screen.x), static_cast<float>(screen.y)});
            }
            return DefWindowProcW(window_, message, wparam, lparam);
        }
        case WM_EXITSIZEMOVE:
            if (move_preview_) {
                move_preview_(std::nullopt);
            }
            if (std::exchange(moving_window_, false) && move_completed_) {
                POINT screen{};
                RECT  final{};
                if (GetCursorPos(&screen) && GetWindowRect(window_, &final) && !EqualRect(&move_start_, &final)) {
                    move_completed_({static_cast<float>(screen.x), static_cast<float>(screen.y)});
                }
            }
            if (bounds_completed_) {
                bounds_completed_();
            }
            return 0;
        case WM_DROPFILES: {
            auto const drop = reinterpret_cast<HDROP>(wparam);
            struct ReleaseDrop {
                HDROP handle;
                ~ReleaseDrop() { DragFinish(handle); }
            } release{drop};
            POINT position{};
            if (!file_drop_ || !DragQueryPoint(drop, &position)) {
                return 0;
            }
            auto const                         count = DragQueryFileW(drop, 0xFFFFFFFFU, nullptr, 0U);
            std::vector<std::filesystem::path> paths;
            paths.reserve(count);
            for (UINT i = 0U; i < count; ++i) {
                auto const   length = DragQueryFileW(drop, i, nullptr, 0);
                std::wstring path(static_cast<std::size_t>(length) + 1ULL, L'\0');
                if (length && DragQueryFileW(drop, i, path.data(), length + 1U) == length) {
                    path.resize(length);
                    paths.emplace_back(std::move(path));
                }
            }
            file_drop_(position, std::move(paths));
            return 0;
        }
        case WM_ACTIVATE:
            if (LOWORD(wparam) == WA_INACTIVE) {
                cancel_window_move();
                cancel_pointer_interaction();
            }
            return DefWindowProcW(window_, message, wparam, lparam);
        case WM_CANCELMODE:
            cancel_window_move();
            cancel_pointer_interaction();
            return DefWindowProcW(window_, message, wparam, lparam);
        case WM_DPICHANGED: {
            constexpr UINT flags{SWP_NOACTIVATE | SWP_NOZORDER};
            if (auto const& [left, top, right, bottom] = *reinterpret_cast<RECT const*>(lparam);
                SetWindowPos(window_, nullptr, left, top, right - left, bottom - top, flags) == FALSE) {
                log_format(core::LogLevel::Warning, "window", "DPI window resize failed (error {})", GetLastError());
            }
            redraw_ = true;
            refresh_ime_candidate();
            return 0;
        }
        case WM_FONTCHANGE:
            font_changed_ = true;
            redraw_ = true;
            return 0;
        case text_scale_message:
            text_scale_changed_ = true;
            redraw_ = true;
            return 0;
        case WM_CLOSE:
            if (DestroyWindow(window_) == FALSE) {
                log_format(core::LogLevel::Warning, "window", "Window close failed (error {})", GetLastError());
            }
            return 0;
        case WM_DESTROY:
            if (!tool_window_ && quit_on_destroy_) {
                PostQuitMessage(0);
            }
            return 0;
        case WM_NCDESTROY: {
            auto const handle = std::exchange(window_, nullptr);
            TextScaleWatcher::instance().unsubscribe(handle);
            static_cast<void>(RemovePropW(handle, native_appearance_property));
            static_cast<void>(SetWindowLongPtrW(handle, GWLP_USERDATA, 0));
            return DefWindowProcW(handle, message, wparam, lparam);
        }
        case WM_GETMINMAXINFO: {
            auto const style = static_cast<DWORD>(GetWindowLongPtrW(window_, GWL_STYLE));
            if ((style & WS_THICKFRAME) == 0U) {
                return DefWindowProcW(window_, message, wparam, lparam);
            }
            auto&      limits = *reinterpret_cast<MINMAXINFO*>(lparam);
            UINT const window_dpi = GetDpiForWindow(window_);
            int const  dpi = window_dpi > 0U && window_dpi <= static_cast<UINT>(std::numeric_limits<int>::max())
                                 ? static_cast<int>(window_dpi)
                                 : USER_DEFAULT_SCREEN_DPI;
            limits.ptMinTrackSize = {.x = MulDiv(640, dpi, USER_DEFAULT_SCREEN_DPI), .y = MulDiv(440, dpi, USER_DEFAULT_SCREEN_DPI)};
            MONITORINFO monitor{};
            monitor.cbSize = static_cast<DWORD>(sizeof(monitor));
            if (GetMonitorInfoW(MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST), &monitor) != FALSE) {
                auto const& work = monitor.rcWork;
                limits.ptMaxPosition = {.x = work.left - monitor.rcMonitor.left, .y = work.top - monitor.rcMonitor.top};
                limits.ptMaxSize = {.x = work.right - work.left, .y = work.bottom - work.top};
                limits.ptMinTrackSize.x = std::min(limits.ptMinTrackSize.x, (work.right - work.left) / 2);
                limits.ptMinTrackSize.y = std::min(limits.ptMinTrackSize.y, (work.bottom - work.top) / 2);
            }
            return 0;
        }
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            static_cast<void>(BeginPaint(window_, &paint));
            static_cast<void>(EndPaint(window_, &paint));
            redraw_ = true;
            return 0;
        }
        case WM_MOVE:
        case WM_SIZE:
            redraw_ = true;
            return 0;
        default:
            return DefWindowProcW(window_, message, wparam, lparam);
    }
}

void Window::begin_mouse_look(POINT const position) {
    INPUT_MESSAGE_SOURCE source{};
    bool const           hardware_mouse = GetCurrentInputMessageSource(&source) != FALSE && source.originId == IMO_HARDWARE;
    if (GetForegroundWindow() == window_) {
        static_cast<void>(SetFocus(window_));
    }
    if (!acquire_pointer_capture(window_)) {
        return;
    }
    looking_ = true;
    mouse_ = position;
    POINT cursor{};
    if (GetCursorPos(&cursor)) {
        look_cursor_position_ = cursor;
    }
    static_cast<void>(SetCursor(nullptr));
    // Injected mouse input can move the system cursor without supplying raw motion.
    if (!hardware_mouse) {
        return;
    }
    RAWINPUTDEVICE const device{
        .usUsagePage = HID_USAGE_PAGE_GENERIC, .usUsage = HID_USAGE_GENERIC_MOUSE, .dwFlags = 0U, .hwndTarget = window_};
    constexpr UINT device_size{sizeof(device)};
    raw_mouse_registered_ = RegisterRawInputDevices(&device, 1U, device_size) != FALSE;
    if (!raw_mouse_registered_) {
        log_format(core::LogLevel::Debug, "window", "Raw mouse registration failed (error {})", GetLastError());
    } else {
        RECT  previous{};
        POINT begin{.x = scene_region_.left, .y = scene_region_.top};
        POINT end{.x = scene_region_.right, .y = scene_region_.bottom};
        if (GetClipCursor(&previous) && ClientToScreen(window_, &begin) && ClientToScreen(window_, &end)) {
            RECT bounds{.left = std::max(begin.x, previous.left),
                        .top = std::max(begin.y, previous.top),
                        .right = std::min(end.x, previous.right),
                        .bottom = std::min(end.y, previous.bottom)};
            if (!IsRectEmpty(&bounds) && ClipCursor(&bounds)) {
                look_previous_clip_ = previous;
            }
        }
    }
}

void Window::end_mouse_look() {
    looking_ = false;
    if (auto const clip = std::exchange(look_previous_clip_, std::nullopt)) {
        static_cast<void>(ClipCursor(&*clip));
    }
    if (auto const position = std::exchange(look_cursor_position_, std::nullopt); position && GetForegroundWindow() == window_) {
        static_cast<void>(SetCursorPos(position->x, position->y));
    }
    static_cast<void>(SetCursor(LoadCursorW(nullptr, IDC_ARROW)));
    absolute_mouse_.reset();
    if (std::exchange(raw_mouse_registered_, false)) {
        constexpr RAWINPUTDEVICE device{
            .usUsagePage = HID_USAGE_PAGE_GENERIC, .usUsage = HID_USAGE_GENERIC_MOUSE, .dwFlags = RIDEV_REMOVE, .hwndTarget = nullptr};
        constexpr UINT device_size{sizeof(device)};
        if (RegisterRawInputDevices(&device, 1U, device_size) == FALSE) {
            log_format(core::LogLevel::Debug, "window", "Raw mouse removal failed (error {})", GetLastError());
        }
    }
}

void Window::read_raw_mouse(HRAWINPUT handle) {
    RAWINPUT       data{};
    UINT           size{sizeof(data)};
    constexpr UINT header_size{sizeof(RAWINPUTHEADER)};
    if (auto const copied = GetRawInputData(handle, RID_INPUT, &data, &size, header_size);
        copied == std::numeric_limits<UINT>::max() || copied < offsetof(RAWINPUT, data) + sizeof(RAWMOUSE) ||
        data.header.dwType != RIM_TYPEMOUSE) {
        return;
    }
    auto const& mouse = data.data.mouse;
    if ((static_cast<unsigned>(mouse.usFlags) & static_cast<unsigned>(MOUSE_MOVE_ABSOLUTE)) == 0U) {
        add_mouse_delta({.x = mouse.lLastX, .y = mouse.lLastY});
        absolute_mouse_.reset();
        return;
    }
    POINT const position = raw_mouse_position(mouse);
    if (absolute_mouse_ && absolute_mouse_->device == data.header.hDevice) {
        auto const [previous_x, previous_y] = absolute_mouse_->position;
        add_mouse_delta({.x = position.x - previous_x, .y = position.y - previous_y});
    }
    absolute_mouse_ = AbsoluteMouseSample{.device = data.header.hDevice, .position = position};
}

void Window::add_mouse_delta(POINT const delta) {
    auto const add = [](LONG const current, LONG const movement) {
        constexpr auto low = static_cast<long long>(std::numeric_limits<LONG>::min());
        constexpr auto high = static_cast<long long>(std::numeric_limits<LONG>::max());
        return static_cast<LONG>(std::clamp(static_cast<long long>(current) + movement, low, high));
    };
    mouse_delta_.x = add(mouse_delta_.x, delta.x);
    mouse_delta_.y = add(mouse_delta_.y, delta.y);
}

void Window::cancel_pointer_interaction() {
    if (looking_) {
        end_mouse_look();
    }
    mouse_delta_ = {};
    if (std::exchange(dragging_, false)) {
        pointer_events_.push_back({.phase = PointerPhase::Cancel, .point = {}});
    }
    if (bool const ui_captured = std::exchange(ui_capture_, false); ui_captured && ui_input_) {
        static_cast<void>(ui_input_({.type = core::InputType::PointerCancel, .position = {}}));
    }
    release_pointer_capture(window_);
}

void Window::suspend_scene_input() {
    if (looking_ || dragging_) {
        cancel_pointer_interaction();
    }
    pressed_ = {};
    pointer_events_.clear();
    mouse_delta_ = {};
}

void Window::reset_scene_input() {
    suspend_scene_input();
    // GetKeyState still reports keys held while the previous World was active.
    // If the snapshot fails, require a fresh press for every key.
    if (!GetKeyboardState(held_at_reset_.data())) {
        held_at_reset_.fill(0x80);
    }
}

void Window::cancel_window_move() {
    if (std::exchange(moving_window_, false) && move_preview_) {
        move_preview_(std::nullopt);
    }
}

std::optional<LRESULT> Window::input_message(UINT const message, WPARAM const wparam, LPARAM const lparam) {
    if ((message == WM_KEYDOWN || message == WM_SYSKEYDOWN) && wparam < held_at_reset_.size() && !(lparam & (1LL << 30))) {
        // A release may have gone to another window. Only a fresh press resumes navigation.
        held_at_reset_[wparam] = 0;
    }
    POINT window_point{.x = GET_X_LPARAM(lparam), .y = GET_Y_LPARAM(lparam)};
    if ((message == WM_MOUSEWHEEL || message == WM_MOUSEHWHEEL) && ScreenToClient(window_, &window_point) == FALSE) {
        return std::nullopt;
    }
    POINT const point{.x = window_point.x - scene_region_.left, .y = window_point.y - scene_region_.top};
    bool const  shift = GetKeyState(VK_SHIFT) < 0;
    bool const  control = GetKeyState(VK_CONTROL) < 0;
    bool const  alt = GetKeyState(VK_MENU) < 0;
    auto const  route = [&](core::InputType const type, core::PointerButton const button = core::PointerButton::None,
                            unsigned const clicks = 1U) {
        if (!ui_input_) {
            return false;
        }
        float const      scale = dpi_scale();
        core::InputEvent event{
            .type = type,
            .position = {.x = static_cast<float>(window_point.x) / scale, .y = static_cast<float>(window_point.y) / scale},
            .button = button};
        event.shift = shift;
        event.control = control;
        event.alt = alt;
        event.clicks = clicks;
        if (type == core::InputType::Wheel) {
            auto const delta = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wparam)) / static_cast<float>(WHEEL_DELTA);
            if (message == WM_MOUSEHWHEEL) {
                event.wheel_horizontal = delta;
            } else {
                event.wheel = delta;
            }
        }
        if (type == core::InputType::KeyDown || type == core::InputType::KeyUp) {
            event.key = static_cast<unsigned>(wparam);
            event.repeat = (lparam & (1LL << 30)) != 0;
        }
        if (type == core::InputType::Text) {
            event.character = static_cast<wchar_t>(wparam);
        }
        return ui_input_(event);
    };
    using enum core::InputType;
    using enum core::PointerButton;
    auto const over_scene = [&] { return scene_hit_ && scene_hit_(window_point); };
    auto const ime_update = [&](LPARAM const flags) {
        if (!ui_input_ || !caret_) {
            return false;
        }
        auto const caret = caret_();
        if (!caret) {
            return false;
        }
        auto const context = ImmGetContext(window_);
        if (context == nullptr) {
            return false;
        }
        struct Release {
            HWND window;
            HIMC context;
            ~Release() { static_cast<void>(ImmReleaseContext(window, context)); }
        } release{.window = window_, .context = context};
        auto const composition = [context](DWORD const kind) -> std::wstring {
            constexpr auto code_unit_bytes = static_cast<LONG>(sizeof(wchar_t));
            auto const     bytes = ImmGetCompositionStringW(context, kind, nullptr, 0U);
            if (bytes <= 0 || bytes % code_unit_bytes != 0) {
                return {};
            }
            std::wstring value(static_cast<std::size_t>(bytes / code_unit_bytes), L'\0');
            auto const   read = ImmGetCompositionStringW(context, kind, value.data(), static_cast<DWORD>(bytes));
            if (read <= 0 || read > bytes || read % code_unit_bytes != 0) {
                return {};
            }
            value.resize(static_cast<std::size_t>(read / code_unit_bytes));
            return value;
        };
        if ((flags & static_cast<LPARAM>(GCS_RESULTSTR)) != 0) {
            auto const value = composition(GCS_RESULTSTR);
            if (!value.empty()) {
                static_cast<void>(ui_input_({.type = CompositionCommit, .position = {}, .text = value}));
            }
        }
        if ((flags & static_cast<LPARAM>(GCS_COMPSTR | GCS_CURSORPOS)) != 0) {
            auto const value = composition(GCS_COMPSTR);
            auto const position = ImmGetCompositionStringW(context, GCS_CURSORPOS, nullptr, 0U);
            static_cast<void>(ui_input_({.type = CompositionUpdate,
                                         .position = {},
                                         .text = value,
                                         .composition_caret = static_cast<std::size_t>(std::max(0L, position))}));
        }
        auto const    bounds = caret_().value_or(*caret);
        float const   scale = dpi_scale();
        POINT const   insertion{.x = std::lround(bounds.x * scale), .y = std::lround(bounds.bottom() * scale)};
        CANDIDATEFORM candidate{
            .dwIndex = 0U,
            .dwStyle = CFS_EXCLUDE,
            .ptCurrentPos = insertion,
            .rcArea = {.left = insertion.x, .top = std::lround(bounds.y * scale), .right = insertion.x + 1, .bottom = insertion.y}};
        if (ImmSetCandidateWindow(context, &candidate) == FALSE) {
            log_format(core::LogLevel::Debug, "window", "Could not position the IME candidate window");
        }
        return true;
    };
    auto const route_text = [&](std::wstring_view const value) {
        if (ui_input_ && !value.empty()) {
            static_cast<void>(ui_input_({.type = Text, .position = {}, .text = value}));
        }
    };
    switch (message) {
        case WM_SETCURSOR:
            if (looking_) {
                static_cast<void>(SetCursor(nullptr));
                return TRUE;
            }
            if (LOWORD(lparam) == HTCLIENT && ui_cursor_ != core::Cursor::Arrow && !dragging_) {
                set_ui_cursor(ui_cursor_);
                return TRUE;
            }
            return std::nullopt;
        case WM_KEYDOWN:
            if (wparam == VK_ESCAPE) {
                cancel_window_move();
            }
            if (wparam == VK_PROCESSKEY ||
                (ime_composing_ && (wparam == VK_RETURN || wparam == VK_ESCAPE || wparam == VK_TAB || wparam == VK_LEFT ||
                                    wparam == VK_RIGHT || wparam == VK_UP || wparam == VK_DOWN))) {
                return std::nullopt;
            }
            if (!route(KeyDown) && scene_focused_ && !control && !alt && wparam < pressed_[shift].size() && (lparam & (1LL << 30)) == 0) {
                // Preserve modifiers from keydown even if released before polling.
                pressed_[shift][wparam] = true;
            }
            return 0;
        case WM_SYSKEYDOWN:
            if (alt && (wparam == VK_F4 || wparam == VK_SPACE || wparam == VK_TAB || wparam == VK_ESCAPE)) {
                return std::nullopt;
            }
            if (!ime_composing_ && route(KeyDown)) {
                return 0;
            }
            return std::nullopt;
        case WM_KEYUP:
            route(KeyUp);
            return 0;
        case WM_SYSKEYUP:
            route(KeyUp);
            return std::nullopt;
        case WM_CHAR: {
            auto const code = static_cast<wchar_t>(wparam);
            if (code >= 0xd800 && code <= 0xdbff) {
                lead_surrogate_ = code;
            } else {
                auto const lead = std::exchange(lead_surrogate_, wchar_t{});
                if (code >= 0xdc00 && code <= 0xdfff) {
                    if (lead != L'\0') {
                        wchar_t const pair[]{lead, code};
                        route_text({pair, 2U});
                    }
                } else if (code >= L' ' && code != 0x7f) {
                    route_text({&code, 1U});
                }
            }
            return 0;
        }
        case WM_IME_SETCONTEXT:
            return DefWindowProcW(window_, message, wparam, lparam & ~ISC_SHOWUICOMPOSITIONWINDOW);
        case WM_IME_STARTCOMPOSITION:
            ime_composing_ = ime_update(0);
            return ime_composing_ ? std::optional<LRESULT>{0} : std::nullopt;
        case WM_IME_COMPOSITION:
            return ime_update(lparam) ? std::optional<LRESULT>{0} : std::nullopt;
        case WM_IME_ENDCOMPOSITION:
            ime_composing_ = false;
            return ui_input_ && ui_input_({.type = CompositionEnd, .position = {}}) ? std::optional<LRESULT>{0} : std::nullopt;
        case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL:
            route(Wheel);
            return 0;
        case WM_XBUTTONDOWN:
        case WM_XBUTTONDBLCLK:
            if (!looking_ && !dragging_ &&
                route(PointerDown, GET_XBUTTON_WPARAM(wparam) == XBUTTON1 ? Back : Forward, message == WM_XBUTTONDBLCLK ? 2U : 1U)) {
                return TRUE;
            }
            return std::nullopt;
        case WM_XBUTTONUP:
            if (route(PointerUp, GET_XBUTTON_WPARAM(wparam) == XBUTTON1 ? Back : Forward)) {
                return TRUE;
            }
            return std::nullopt;
        case WM_MOUSELEAVE:
            track_mouse_ = false;
            route(PointerLeave);
            return 0;
        case WM_RBUTTONDBLCLK:
        case WM_RBUTTONDOWN:
            if (!dragging_ && !looking_ && !route(PointerDown, Right, message == WM_RBUTTONDBLCLK ? 2U : 1U) && over_scene()) {
                focus_scene();
                begin_mouse_look(point);
            }
            return 0;
        case WM_MBUTTONDOWN:
        case WM_MBUTTONDBLCLK:
            route(PointerDown, Middle, message == WM_MBUTTONDBLCLK ? 2U : 1U);
            return 0;
        case WM_MBUTTONUP:
            route(PointerUp, Middle);
            return 0;
        case WM_INPUT:
            if (looking_ && raw_mouse_registered_ && GET_RAWINPUT_CODE_WPARAM(wparam) == RIM_INPUT) {
                read_raw_mouse(reinterpret_cast<HRAWINPUT>(lparam));
            }
            // Foreground raw messages need the normal window-procedure cleanup.
            return DefWindowProcW(window_, message, wparam, lparam);
        case WM_MOUSEMOVE:
            if (!track_mouse_) {
                TRACKMOUSEEVENT track{
                    .cbSize = static_cast<DWORD>(sizeof(TRACKMOUSEEVENT)), .dwFlags = TME_LEAVE, .hwndTrack = window_, .dwHoverTime = 0U};
                track_mouse_ = TrackMouseEvent(&track) != FALSE;
            }
            if (!looking_ && !dragging_) {
                route(PointerMove);
            }
            if (looking_ && !raw_mouse_registered_) {
                add_mouse_delta({.x = point.x - mouse_.x, .y = point.y - mouse_.y});
                mouse_ = point;
            }
            if (dragging_) {
                if (!pointer_events_.empty() && pointer_events_.back().phase == PointerPhase::Drag) {
                    pointer_events_.back().point = point;
                } else {
                    pointer_events_.push_back({.phase = PointerPhase::Drag, .point = point});
                }
            }
            return 0;
        case WM_RBUTTONUP:
            if (looking_) {
                end_mouse_look();
                release_pointer_capture(window_);
            } else {
                route(PointerUp, Right);
            }
            return 0;
        case WM_LBUTTONDBLCLK:
        case WM_LBUTTONDOWN:
            if (looking_) {
                return 0;
            }
            if (GetForegroundWindow() == window_) {
                static_cast<void>(SetFocus(window_));
            }
            if (route(PointerDown, Left, message == WM_LBUTTONDBLCLK ? 2U : 1U) || !over_scene()) {
                scene_focused_ = false;
                return 0;
            }
            if (GetForegroundWindow() == window_ && !acquire_pointer_capture(window_)) {
                return 0;
            }
            focus_scene();
            dragging_ = true;
            pointer_events_.push_back({.phase = PointerPhase::Press, .point = point});
            return 0;
        case WM_LBUTTONUP:
            if (std::exchange(dragging_, false)) {
                pointer_events_.push_back({.phase = PointerPhase::Release, .point = point});
                release_pointer_capture(window_);
            } else {
                route(PointerUp, Left);
            }
            return 0;
        case WM_CAPTURECHANGED:
            if (moving_window_) {
                // The system can release capture before WM_EXITSIZEMOVE on a normal drop.
                if (lparam != 0 || GetAsyncKeyState(VK_LBUTTON) < 0) {
                    cancel_window_move();
                } else if (move_preview_) {
                    move_preview_(std::nullopt);
                }
            }
            if (looking_ || dragging_ || ui_capture_) {
                cancel_pointer_interaction();
            }
            return 0;
        case WM_KILLFOCUS:
            pressed_ = {};
            ime_composing_ = false;
            lead_surrogate_ = L'\0';
            cancel_window_move();
            cancel_pointer_interaction();
            route(FocusLost);
            return std::nullopt;
        case WM_SETFOCUS:
            route(FocusGained);
            return std::nullopt;
        default:
            return std::nullopt;
    }
}
} // namespace tajs::platform
