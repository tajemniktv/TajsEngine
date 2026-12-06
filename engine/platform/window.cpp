#include "engine/platform/window.h"
#include "engine/core/log.h"
#include "engine/platform/message_timer.h"
#include "engine/platform/window_appearance.h"

#include <commdlg.h>
#include <dwmapi.h>
#include <hidusage.h>
#include <imm.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace tajs::platform
    {
    namespace
        {
        constexpr auto class_name            = L"TajsEngineEditor";
        constexpr auto native_level_filter   = L"TajsEngine level (*.tlevel)\0*.tlevel\0";
        constexpr auto native_project_filter = L"TajsEngine project (*.tproject)\0*.tproject\0";
        constexpr auto open_filter           = L"TajsEngine files and glTF\0*.tproject;*.tlevel;*.gltf;*.glb\0"
                L"TajsEngine projects\0*.tproject\0"
                L"TajsEngine levels\0*.tlevel\0"
                L"glTF scene (*.gltf;*.glb)\0*.gltf;*.glb\0";
        constexpr auto capture_filter     = L"PNG image (*.png)\0*.png\0";
        constexpr auto environment_filter = L"Radiance HDR (*.hdr)\0*.hdr\0";
        constexpr auto mesh_asset_filter  = L"glTF mesh asset (*.gltf, *.glb)\0*.gltf;*.glb\0";
        constexpr auto texture_filter     = L"PNG or JPEG image (*.png, *.jpg, *.jpeg)\0*.png;*.jpg;*.jpeg\0";

        bool acquire_pointer_capture(HWND window)
            {
            // SetCapture returns the previous target. GetCapture confirms the new target.
            static_cast <void>(SetCapture(window));
            return GetCapture() == window;
            }

        void release_pointer_capture(HWND window)
            {
            if (window != nullptr && GetCapture() == window && ReleaseCapture() == FALSE)
                {
                log_format(core::LogLevel::Debug, "window", "Pointer capture release failed (error {})", GetLastError());
                }
            }

        DWORD set_window_long(HWND window, int const index, LONG_PTR const value)
            {
            SetLastError(ERROR_SUCCESS);
            return SetWindowLongPtrW(window, index, value) == 0 ? GetLastError() : ERROR_SUCCESS;
            }

        void destroy_menu(HMENU menu) noexcept
            {
            if (menu != nullptr && DestroyMenu(menu) == FALSE)
                {
                log_format(core::LogLevel::Debug, "window", "Could not destroy the unattached window menu");
                }
            }

        void destroy_shortcuts(HACCEL shortcuts) noexcept
            {
            if (shortcuts != nullptr && DestroyAcceleratorTable(shortcuts) == FALSE)
                {
                log_format(core::LogLevel::Debug, "window", "Could not destroy the window shortcut table");
                }
            }

        POINT raw_mouse_position(RAWMOUSE const & mouse)
            {
            bool const virtual_desktop = (static_cast <unsigned>(mouse . usFlags) & static_cast <unsigned>(MOUSE_VIRTUAL_DESKTOP)) != 0U;
            int const  width           = GetSystemMetrics(virtual_desktop ? SM_CXVIRTUALSCREEN : SM_CXSCREEN);
            int const  height          = GetSystemMetrics(virtual_desktop ? SM_CYVIRTUALSCREEN : SM_CYSCREEN);
            int const  x               = virtual_desktop ? GetSystemMetrics(SM_XVIRTUALSCREEN) : 0;
            int const  y               = virtual_desktop ? GetSystemMetrics(SM_YVIRTUALSCREEN) : 0;
            return {
                    .x = x + MulDiv(mouse . lLastX, std::max(0, width - 1), 65535),
                    .y = y + MulDiv(mouse . lLastY, std::max(0, height - 1), 65535)
                    };
            }
        }

    Window::Window(HMENU menu)
        {
        auto const      instance = GetModuleHandleW(nullptr);
        WNDCLASSW const window_class{
                .style         = static_cast <UINT>(CS_DBLCLKS),
                .lpfnWndProc   = procedure,
                .cbClsExtra    = 0,
                .cbWndExtra    = 0,
                .hInstance     = instance,
                .hIcon         = nullptr,
                .hCursor       = LoadCursorW(nullptr, IDC_ARROW),
                .hbrBackground = nullptr,
                .lpszMenuName  = nullptr,
                .lpszClassName = class_name
                };
        if (RegisterClassW(&window_class) == 0U)
            {
            auto const error = GetLastError();
            destroy_menu(menu);
            throw std::system_error(static_cast <int>(error), std::system_category(), "Could not register the viewer window");
            }
        constexpr DWORD style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
        RECT            desired{.left = 0, .top = 0, .right = 1440, .bottom = 840};
        if (AdjustWindowRect(&desired, style, menu != nullptr ? TRUE : FALSE) == FALSE)
            {
            auto const error = GetLastError();
            destroy_menu(menu);
            throw std::system_error(static_cast <int>(error), std::system_category(), "Could not size the viewer window");
            }
        window_ = CreateWindowExW(
                                  0U,
                                  class_name,
                                  L"TajsEngine",
                                  style,
                                  CW_USEDEFAULT,
                                  CW_USEDEFAULT,
                                  desired . right - desired . left,
                                  desired . bottom - desired . top,
                                  nullptr,
                                  menu,
                                  instance,
                                  this
                                 );
        if (window_ == nullptr)
            {
            auto const error = GetLastError();
            destroy_menu(menu);
            throw std::system_error(static_cast <int>(error), std::system_category(), "Could not create the viewer window");
            }
        constexpr BOOL  dark_title = TRUE;
        constexpr DWORD attr_size{sizeof(dark_title)};
        if (auto const result = DwmSetWindowAttribute(window_, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark_title, attr_size);
            FAILED(result))
            {
            log_format(core::LogLevel::Debug, "window", "Dark title bar unavailable (HRESULT 0x{:08X})", static_cast <DWORD>(result));
            }
        }

    Window::~Window()
        {
        handler_          = {};
        ui_input_         = {};
        scene_hit_        = {};
        caption_drag_     = {};
        caption_maximize_ = {};
        destroy_shortcuts(shortcuts_);
        if (window_ != nullptr && DestroyWindow(window_) == FALSE)
            {
            log_format(core::LogLevel::Debug, "window", "Window destruction failed (error {})", GetLastError());
            }
        }

    void Window::show(bool const activate) const
        {
        if (!activate)
            {
            auto const style = GetWindowLongPtrW(window_, GWL_EXSTYLE);
            if (auto const error = set_window_long(window_, GWL_EXSTYLE, style | WS_EX_NOACTIVATE); error != ERROR_SUCCESS)
                {
                throw std::system_error(static_cast <int>(error), std::system_category(), "Could not set the viewer window activation style");
                }
            }
        static_cast <void>(ShowWindow(window_, activate ? SW_SHOW : SW_SHOWNOACTIVATE));
        if (activate)
            {
            static_cast <void>(SetFocus(window_));
            }
        }

    void Window::set_handler(Handler handler)
        {
        handler_ = std::move(handler);
        }

    void Window::use_client_caption(PointTest draggable, PointTest maximize_button)
        {
        auto const style = GetWindowLongPtrW(window_, GWL_STYLE);
        if (auto const error = set_window_long(window_, GWL_STYLE, style & ~WS_CAPTION); error != ERROR_SUCCESS)
            {
            throw std::system_error(static_cast <int>(error), std::system_category(), "Could not set the viewer window caption style");
            }
        caption_drag_     = std::move(draggable);
        caption_maximize_ = std::move(maximize_button);
        constexpr DWM_WINDOW_CORNER_PREFERENCE corners = DWMWCP_ROUND;
        constexpr DWORD attr_size{sizeof(corners)};
        if (auto const result = DwmSetWindowAttribute(window_, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, attr_size);
            FAILED(result))
            {
            log_format(core::LogLevel::Debug, "window", "Rounded window corners unavailable (HRESULT 0x{:08X})", static_cast <DWORD>(result));
            }
        constexpr UINT flags{SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED};
        if (SetWindowPos(window_, nullptr, 0, 0, 0, 0, flags) == FALSE)
            {
            throw std::system_error(static_cast <int>(GetLastError()), std::system_category(), "Could not refresh the viewer window frame");
            }
        }

    void Window::set_ui_input(UiHandler input, PointTest scene_hit, CaretQuery caret)
        {
        ui_input_  = std::move(input);
        scene_hit_ = std::move(scene_hit);
        caret_     = std::move(caret);
        }

    void Window::set_ui_capture(bool const capture)
        {
        if (capture == ui_capture_)
            {
            return;
            }
        if (capture && GetForegroundWindow() == window_ && !acquire_pointer_capture(window_))
            {
            // The UI already began the interaction. Cancel it if Windows cannot route the release.
            if (ui_input_)
                {
                static_cast <void>(ui_input_({.type = ui::InputType::PointerCancel, .position = {}}));
                }
            return;
            }
        ui_capture_ = capture;
        if (!capture && !looking_ && !dragging_)
            {
            release_pointer_capture(window_);
            }
        }

    void Window::set_shortcuts(std::span <ACCEL> shortcuts)
        {
        if (!std::in_range <int>(shortcuts . size()))
            {
            throw std::length_error("Too many window shortcuts.");
            }
        HACCEL next = nullptr;
        if (!shortcuts . empty())
            {
            next = CreateAcceleratorTableW(shortcuts . data(), static_cast <int>(shortcuts . size()));
            if (next == nullptr)
                {
                throw std::runtime_error("Could not create the window shortcut table.");
                }
            }
        destroy_shortcuts(std::exchange(shortcuts_, next));
        }

    bool Window::poll() const
        {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0U, 0U, PM_REMOVE) != FALSE)
            {
            if (message . message == WM_QUIT)
                {
                return false;
                }
            if (auto const root = message . hwnd != nullptr ? GetAncestor(message . hwnd, GA_ROOT) : nullptr;
                root != nullptr && root != window_ && GetWindow(root, GW_OWNER) == window_)
                {
                if (IsDialogMessageW(root, &message) != FALSE)
                    {
                    continue;
                    }
                }
            else
                {
                if (shortcuts_ != nullptr && !ime_composing_ && TranslateAcceleratorW(window_, shortcuts_, &message) != 0)
                    {
                    continue;
                    }
                }
            static_cast <void>(TranslateMessage(&message));
            static_cast <void>(DispatchMessageW(&message));
            }
        return true;
        }

    bool Window::take_key(unsigned key)
        {
        return key < pressed_ . size() && std::exchange(pressed_[key], false);
        }

    bool Window::take_redraw()
        {
        return std::exchange(redraw_, false);
        }

    bool Window::down(int const key) const
        {
        return scene_focused_ && GetForegroundWindow() == window_ && GetFocus() == window_ && GetKeyState(key) < 0;
        }

    POINT Window::take_mouse_delta()
        {
        return std::exchange(mouse_delta_, POINT{});
        }

    std::vector <PointerEvent> Window::take_pointer_events()
        {
        return std::exchange(pointer_events_, {});
        }

    SIZE Window::viewport_size() const
        {
        return {.cx = scene_region_ . right - scene_region_ . left, .cy = scene_region_ . bottom - scene_region_ . top};
        }

    SIZE Window::client_size() const
        {
        RECT rect{};
        if (IsIconic(window_) != FALSE || GetClientRect(window_, &rect) == FALSE)
            {
            return {};
            }
        return {.cx = rect . right, .cy = rect . bottom};
        }

    float Window::dpi_scale() const
        {
        auto const dpi = GetDpiForWindow(window_);
        return dpi != 0U ? static_cast <float>(dpi) / static_cast <float>(USER_DEFAULT_SCREEN_DPI) : 1.0f;
        }

    void Window::title(std::wstring const & text) const
        {
        if (SetWindowTextW(window_, text . c_str()) == FALSE)
            {
            log_format(core::LogLevel::Debug, "window", "Window title update failed (error {})", GetLastError());
            }
        }

    std::filesystem::path Window::select_scene() const
        {
        return file_dialog(false, open_filter, nullptr, {});
        }

    std::filesystem::path Window::select_mesh_asset() const
        {
        return file_dialog(false, mesh_asset_filter, L"gltf", {});
        }

    std::filesystem::path Window::select_material_texture() const
        {
        return file_dialog(false, texture_filter, nullptr, {});
        }

    void Window::wait_for_events(DWORD const timeout)
        {
        wait_for_window_messages(timeout);
        }

    std::filesystem::path Window::select_scene_destination(std::wstring const & filename) const
        {
        return file_dialog(true, native_level_filter, L"tlevel", filename);
        }

    std::filesystem::path Window::select_project_destination(std::wstring const & filename) const
        {
        return file_dialog(true, native_project_filter, L"tproject", filename);
        }

    std::filesystem::path Window::select_environment() const
        {
        return file_dialog(false, environment_filter, L"hdr", {});
        }

    std::filesystem::path Window::select_capture(std::wstring const & filename) const
        {
        return file_dialog(true, capture_filter, L"png", filename);
        }

    std::filesystem::path Window::file_dialog(
            bool const           save,
            wchar_t const *      filter,
            wchar_t const *      extension,
            std::wstring const & filename
            ) const
        {
        std::array < wchar_t, 32'768U > buffer{};
        static_cast <void>(std::copy_n(filename . begin(), std::min(filename . size(), buffer . size() - 1U), buffer . begin()));
        OPENFILENAMEW options{};
        options . lStructSize  = static_cast <DWORD>(sizeof(options));
        options . hwndOwner    = window_;
        options . lpstrFilter  = filter;
        options . nFilterIndex = 1U;
        options . lpstrFile    = buffer . data();
        options . nMaxFile     = static_cast <DWORD>(buffer . size());
        options . lpstrDefExt  = extension;
        options . Flags        = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST |
                          (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
        if ((save ? GetSaveFileNameW(&options) : GetOpenFileNameW(&options)) != FALSE)
            {
            return buffer . data();
            }
        if (auto const error = CommDlgExtendedError(); error != 0U)
            {
            log_format(core::LogLevel::Error, "window", "File picker failed (error 0x{:08X})", error);
            throw std::runtime_error("Could not open the file picker.");
            }
        return {};
        }

    LRESULT CALLBACK Window::procedure(HWND hwnd, UINT const message, WPARAM const wparam, LPARAM const lparam)
        {
        if (message == WM_NCCREATE)
            {
            auto * window     = static_cast <Window *>(reinterpret_cast <CREATESTRUCTW *>(lparam) -> lpCreateParams);
            if (window == nullptr || set_window_long(hwnd, GWLP_USERDATA, reinterpret_cast <LONG_PTR>(window)) != ERROR_SUCCESS)
                {
                return FALSE;
                }
            window -> window_ = hwnd;
            if (SetPropW(hwnd, native_appearance_property, hwnd) == FALSE)
                {
                log_format(core::LogLevel::Debug, "window", "Native appearance marker unavailable (error {})", GetLastError());
                }
            }
        auto * window = reinterpret_cast <Window *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        return window != nullptr ? window -> on_message(message, wparam, lparam) : DefWindowProcW(hwnd, message, wparam, lparam);
        }

    LRESULT Window::on_message(UINT const message, WPARAM const wparam, LPARAM const lparam)
        {
        if (caption_drag_ && message == WM_NCHITTEST)
        {
            auto const result = DefWindowProcW(window_, message, wparam, lparam);
            if (result != HTCLIENT)
                {
                return result;
                }
            POINT point{.x = GET_X_LPARAM(lparam), .y = GET_Y_LPARAM(lparam)};
            if (ScreenToClient(window_, &point) == FALSE)
                {
                return result;
                }
            if (caption_maximize_ && caption_maximize_(point))
                {
                return HTMAXBUTTON;
                }
            if (caption_drag_(point))
                {
                return HTCAPTION;
                }
            return HTCLIENT;
        }
        if (caption_maximize_ && wparam == HTMAXBUTTON &&
                                           (message == WM_NCMOUSEMOVE || message == WM_NCLBUTTONDOWN || message == WM_NCLBUTTONUP ||
                                            message == WM_NCLBUTTONDBLCLK))
        {
            POINT point{.x = GET_X_LPARAM(lparam), .y = GET_Y_LPARAM(lparam)};
            if (ScreenToClient(window_, &point) == FALSE)
                {
                return DefWindowProcW(window_, message, wparam, lparam);
                }
            auto const client_point = MAKELPARAM(point . x, point . y);
            if (message == WM_NCMOUSEMOVE)
                {
                static_cast <void>(input_message(WM_MOUSEMOVE, 0U, client_point));
                // Windows tracks the nonclient maximize hit to show Snap Layouts.
                return DefWindowProcW(window_, message, wparam, lparam);
                }
            UINT const   client_message = message == WM_NCLBUTTONUP ? WM_LBUTTONUP : WM_LBUTTONDOWN;
            WPARAM const button         = message == WM_NCLBUTTONUP ? 0U : static_cast <WPARAM>(MK_LBUTTON);
            static_cast <void>(input_message(client_message, button, client_point));
            return 0;
        }
        if (caption_maximize_ && message == WM_NCMOUSELEAVE && ui_input_)
        {
            static_cast <void>(ui_input_({.type = ui::InputType::PointerLeave, .position = {}}));
        }
        if (handler_)
            {
            if (auto const result = handler_(message, wparam, lparam))
                {
                return *result;
                }
            }
        if (auto const result = input_message(message, wparam, lparam))
            {
            return *result;
            }
        switch (message)
            {
            case WM_ACTIVATE:
                if (LOWORD(wparam) == WA_INACTIVE)
                    {
                    cancel_pointer_interaction();
                    }
                return DefWindowProcW(window_, message, wparam, lparam);
            case WM_CANCELMODE:
                cancel_pointer_interaction();
                return DefWindowProcW(window_, message, wparam, lparam);
            case WM_DPICHANGED:
                {
                constexpr UINT flags{SWP_NOACTIVATE | SWP_NOZORDER};
                if (auto const & [left, top, right, bottom] = *reinterpret_cast <RECT const *>(lparam);
                    SetWindowPos(
                             window_,
                             nullptr,
                             left,
                             top,
                             right - left,
                             bottom - top,
                             flags
                            ) == FALSE)
                    {
                    log_format(core::LogLevel::Warning, "window", "DPI window resize failed (error {})", GetLastError());
                    }
                redraw_ = true;
                return 0;
                }
            case WM_CLOSE:
                if (DestroyWindow(window_) == FALSE)
                    {
                    log_format(core::LogLevel::Warning, "window", "Window close failed (error {})", GetLastError());
                    }
                return 0;
            case WM_DESTROY:
                PostQuitMessage(0);
                return 0;
            case WM_NCDESTROY:
                {
                auto const handle = std::exchange(window_, nullptr);
                static_cast <void>(RemovePropW(handle, native_appearance_property));
                static_cast <void>(SetWindowLongPtrW(handle, GWLP_USERDATA, 0));
                return DefWindowProcW(handle, message, wparam, lparam);
                }
            case WM_GETMINMAXINFO:
                {
                auto &     limits       = *reinterpret_cast <MINMAXINFO *>(lparam);
                UINT const window_dpi   = GetDpiForWindow(window_);
                int const  dpi          = window_dpi > 0U && window_dpi <= static_cast <UINT>(std::numeric_limits <int>::max()) ?
                                              static_cast <int>(window_dpi) : USER_DEFAULT_SCREEN_DPI;
                limits . ptMinTrackSize = {.x = MulDiv(640, dpi, USER_DEFAULT_SCREEN_DPI), .y = MulDiv(440, dpi, USER_DEFAULT_SCREEN_DPI)};
                MONITORINFO monitor{};
                monitor . cbSize = static_cast <DWORD>(sizeof(monitor));
                if (GetMonitorInfoW(MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST), &monitor) != FALSE)
                    {
                    auto const & work  = monitor . rcWork;
                    RECT         outer = work;
                    if (caption_drag_)
                        {
                        // Windows still insets the client area by the resize frame with a custom caption.
                        // Maximize those invisible margins beyond the work area so the client reaches its edges.
                        auto const style = static_cast <DWORD>(GetWindowLongPtrW(window_, GWL_STYLE));
                        if (auto const extended_style = static_cast <DWORD>(GetWindowLongPtrW(window_, GWL_EXSTYLE));
                            AdjustWindowRectExForDpi(&outer, style, GetMenu(window_) != nullptr ? TRUE : FALSE, extended_style, static_cast <UINT>(dpi)) == FALSE)
                            {
                            outer = work;
                            }
                        }
                    limits . ptMaxPosition      = {.x = outer . left - monitor . rcMonitor . left, .y = outer . top - monitor . rcMonitor . top};
                    limits . ptMaxSize          = {.x = outer . right - outer . left, .y = outer . bottom - outer . top};
                    limits . ptMinTrackSize . x = std::min(limits . ptMinTrackSize . x, (work . right - work . left) / 2);
                    limits . ptMinTrackSize . y = std::min(limits . ptMinTrackSize . y, (work . bottom - work . top) / 2);
                    }
                return 0;
                }
            case WM_PAINT:
                {
                PAINTSTRUCT paint{};
                static_cast <void>(BeginPaint(window_, &paint));
                static_cast <void>(EndPaint(window_, &paint));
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

    void Window::begin_mouse_look(POINT const position)
        {
        INPUT_MESSAGE_SOURCE source{};
        bool const           hardware_mouse = GetCurrentInputMessageSource(&source) != FALSE && source . originId == IMO_HARDWARE;
        if (GetForegroundWindow() == window_)
            {
            static_cast <void>(SetFocus(window_));
            }
        if (!acquire_pointer_capture(window_))
            {
            return;
            }
        looking_ = true;
        mouse_   = position;
        // Injected mouse input can move the system cursor without supplying raw motion.
        if (!hardware_mouse)
            {
            return;
            }
        RAWINPUTDEVICE const device{.usUsagePage = HID_USAGE_PAGE_GENERIC, .usUsage = HID_USAGE_GENERIC_MOUSE, .dwFlags = 0U, .hwndTarget = window_};
        constexpr UINT device_size{sizeof(device)};
        raw_mouse_registered_ = RegisterRawInputDevices(&device, 1U, device_size) != FALSE;
        if (!raw_mouse_registered_)
            {
            log_format(core::LogLevel::Debug, "window", "Raw mouse registration failed (error {})", GetLastError());
            }
        }

    void Window::end_mouse_look()
        {
        looking_ = false;
        absolute_mouse_ . reset();
        if (std::exchange(raw_mouse_registered_, false))
            {
            constexpr RAWINPUTDEVICE device{
                    .usUsagePage = HID_USAGE_PAGE_GENERIC,
                    .usUsage = HID_USAGE_GENERIC_MOUSE,
                    .dwFlags = RIDEV_REMOVE,
                    .hwndTarget = nullptr
                    };
            constexpr UINT device_size{sizeof(device)};
            if (RegisterRawInputDevices(&device, 1U, device_size) == FALSE)
                {
                log_format(core::LogLevel::Debug, "window", "Raw mouse removal failed (error {})", GetLastError());
                }
            }
        }

    void Window::read_raw_mouse(HRAWINPUT handle)
        {
        RAWINPUT data{};
        UINT     size{sizeof(data)};
        constexpr UINT header_size{sizeof(RAWINPUTHEADER)};
        if (auto const copied = GetRawInputData(handle, RID_INPUT, &data, &size, header_size);
            copied == std::numeric_limits <UINT>::max() || copied < offsetof(RAWINPUT, data) + sizeof(RAWMOUSE) ||
            data . header . dwType != RIM_TYPEMOUSE)
            {
            return;
            }
        auto const & mouse = data . data . mouse;
        if ((static_cast <unsigned>(mouse . usFlags) & static_cast <unsigned>(MOUSE_MOVE_ABSOLUTE)) == 0U)
            {
            add_mouse_delta({.x = mouse . lLastX, .y = mouse . lLastY});
            absolute_mouse_ . reset();
            return;
            }
        POINT const position = raw_mouse_position(mouse);
        if (absolute_mouse_ && absolute_mouse_ -> device == data . header . hDevice)
            {
            auto const [previous_x, previous_y] = absolute_mouse_ -> position;
            add_mouse_delta({.x = position . x - previous_x, .y = position . y - previous_y});
            }
        absolute_mouse_ = AbsoluteMouseSample{.device = data . header . hDevice, .position = position};
        }

    void Window::add_mouse_delta(POINT const delta)
        {
        auto const add = [](LONG const current, LONG const movement)
            {
            constexpr auto low  = static_cast <long long>(std::numeric_limits <LONG>::min());
            constexpr auto high = static_cast <long long>(std::numeric_limits <LONG>::max());
            return static_cast <LONG>(std::clamp(static_cast <long long>(current) + movement, low, high));
            };
        mouse_delta_ . x = add(mouse_delta_ . x, delta . x);
        mouse_delta_ . y = add(mouse_delta_ . y, delta . y);
        }

    void Window::cancel_pointer_interaction()
        {
        if (looking_)
            {
            end_mouse_look();
            }
        mouse_delta_ = {};
        if (std::exchange(dragging_, false))
            {
            pointer_events_ . push_back({.phase = PointerPhase::Cancel, .point = {}});
            }
        if (bool const ui_captured = std::exchange(ui_capture_, false); ui_captured && ui_input_)
            {
            static_cast <void>(ui_input_({.type = ui::InputType::PointerCancel, .position = {}}));
            }
        release_pointer_capture(window_);
        }

    std::optional <LRESULT> Window::input_message(UINT const message, WPARAM const wparam, LPARAM const lparam)
        {
        POINT window_point{.x = GET_X_LPARAM(lparam), .y = GET_Y_LPARAM(lparam)};
        if (message == WM_MOUSEWHEEL && ScreenToClient(window_, &window_point) == FALSE)
            {
            return std::nullopt;
            }
        POINT const point{.x = window_point . x - scene_region_ . left, .y = window_point . y - scene_region_ . top};
        bool const  shift   = GetKeyState(VK_SHIFT) < 0;
        bool const  control = GetKeyState(VK_CONTROL) < 0;
        bool const  alt     = GetKeyState(VK_MENU) < 0;
        auto const  route   = [&](ui::InputType const type, ui::PointerButton const button = ui::PointerButton::None, unsigned const clicks = 1U)
            {
            if (!ui_input_)
                {
                return false;
                }
            float const    scale = dpi_scale();
            ui::InputEvent event{.type = type, .position = {.x = static_cast <float>(window_point . x) / scale, .y = static_cast <float>(window_point . y) / scale}, .button = button};
            event . shift   = shift;
            event . control = control;
            event . alt     = alt;
            event . clicks  = clicks;
            if (type == ui::InputType::Wheel)
                {
                event . wheel = static_cast <float>(GET_WHEEL_DELTA_WPARAM(wparam)) / static_cast <float>(WHEEL_DELTA);
                }
            if (type == ui::InputType::KeyDown || type == ui::InputType::KeyUp)
                {
                event . key = static_cast <unsigned>(wparam);
                }
            if (type == ui::InputType::Text)
                {
                event . character = static_cast <wchar_t>(wparam);
                }
            return ui_input_(event);
            };
        using enum ui::InputType;
        using enum ui::PointerButton;
        auto const over_scene = [&] { return scene_hit_ && scene_hit_(window_point); };
        auto const ime_update = [&](LPARAM const flags)
            {
            if (!ui_input_ || !caret_)
                {
                return false;
                }
            auto const caret = caret_();
            if (!caret)
                {
                return false;
                }
            auto const context = ImmGetContext(window_);
            if (context == nullptr)
                {
                return false;
                }
            struct Release
                {
                HWND window;
                HIMC context;
                ~Release() { static_cast <void>(ImmReleaseContext(window, context)); }
                }      release{.window = window_, .context = context};
            auto const composition = [context](DWORD const kind) -> std::wstring
                {
                constexpr auto code_unit_bytes = static_cast <LONG>(sizeof(wchar_t));
                auto const     bytes           = ImmGetCompositionStringW(context, kind, nullptr, 0U);
                if (bytes <= 0 || bytes % code_unit_bytes != 0)
                    {
                    return {};
                    }
                std::wstring value(static_cast <std::size_t>(bytes / code_unit_bytes), L'\0');
                auto const   read = ImmGetCompositionStringW(context, kind, value . data(), static_cast <DWORD>(bytes));
                if (read <= 0 || read > bytes || read % code_unit_bytes != 0)
                    {
                    return {};
                    }
                value . resize(static_cast <std::size_t>(read / code_unit_bytes));
                return value;
                };
            if ((flags & static_cast <LPARAM>(GCS_RESULTSTR)) != 0)
                {
                auto const value = composition(GCS_RESULTSTR);
                if (!value . empty())
                    {
                    static_cast <void>(ui_input_({.type = CompositionCommit, .position = {}, .text = value}));
                    }
                }
            if ((flags & static_cast <LPARAM>(GCS_COMPSTR | GCS_CURSORPOS)) != 0)
                {
                auto const value    = composition(GCS_COMPSTR);
                auto const position = ImmGetCompositionStringW(context, GCS_CURSORPOS, nullptr, 0U);
                static_cast <void>(ui_input_(
                          {
                          .type              = CompositionUpdate,
                          .position          = {},
                          .text              = value,
                          .composition_caret = static_cast <std::size_t>(std::max(0L, position))
                          }
                         ));
                }
            auto const    bounds = caret_() . value_or(*caret);
            float const   scale  = dpi_scale();
            POINT const   insertion{.x = std::lround(bounds . x * scale), .y = std::lround(bounds . bottom() * scale)};
            CANDIDATEFORM candidate{
                    .dwIndex = 0U,
                    .dwStyle = CFS_EXCLUDE,
                    .ptCurrentPos = insertion,
                    .rcArea = {.left = insertion . x, .top = std::lround(bounds . y * scale), .right = insertion . x + 1, .bottom = insertion . y}
                    };
            if (ImmSetCandidateWindow(context, &candidate) == FALSE)
                {
                log_format(core::LogLevel::Debug, "window", "Could not position the IME candidate window");
                }
            return true;
            };
        auto const route_text = [&](std::wstring_view const value)
            {
            if (ui_input_ && !value . empty())
                {
                static_cast <void>(ui_input_({.type = Text, .position = {}, .text = value}));
                }
            };
        switch (message)
            {
            case WM_KEYDOWN:
                if (wparam == VK_PROCESSKEY || (ime_composing_ &&
                                                (wparam == VK_RETURN || wparam == VK_ESCAPE || wparam == VK_TAB ||
                                                 wparam == VK_LEFT || wparam == VK_RIGHT || wparam == VK_UP || wparam == VK_DOWN)))
                    {
                    return std::nullopt;
                    }
                if (!route(KeyDown) && scene_focused_ && !shift && !control && !alt &&
                    wparam < pressed_ . size() && (lparam & (1LL << 30)) == 0)
                    {
                    pressed_[wparam] = true;
                    }
                return 0;
            case WM_KEYUP:
                route(KeyUp);
                return 0;
            case WM_CHAR:
                {
                auto const code = static_cast <wchar_t>(wparam);
                if (code >= 0xd800 && code <= 0xdbff)
                    {
                    lead_surrogate_ = code;
                    }
                else
                    {
                    auto const lead = std::exchange(lead_surrogate_, wchar_t{});
                    if (code >= 0xdc00 && code <= 0xdfff)
                        {
                        if (lead != L'\0')
                            {
                            wchar_t const pair[]{lead, code};
                            route_text({pair, 2U});
                            }
                        }
                    else if (code >= L' ' && code != 0x7f)
                        {
                        route_text({&code, 1U});
                        }
                    }
                return 0;
                }
            case WM_IME_SETCONTEXT:
                return DefWindowProcW(window_, message, wparam, lparam & ~ISC_SHOWUICOMPOSITIONWINDOW);
            case WM_IME_STARTCOMPOSITION:
                ime_composing_ = ime_update(0);
                return ime_composing_ ? std::optional <LRESULT>{0} : std::nullopt;
            case WM_IME_COMPOSITION:
                return ime_update(lparam) ? std::optional <LRESULT>{0} : std::nullopt;
            case WM_IME_ENDCOMPOSITION:
                ime_composing_ = false;
                return ui_input_ && ui_input_({.type = CompositionEnd, .position = {}}) ? std::optional <LRESULT>{0} : std::nullopt;
            case WM_MOUSEWHEEL:
                route(Wheel);
                return 0;
            case WM_MOUSELEAVE:
                track_mouse_ = false;
                route(PointerLeave);
                return 0;
            case WM_RBUTTONDOWN:
                if (!dragging_ && !looking_ && !route(PointerDown, Right) && over_scene())
                    {
                    focus_scene();
                    begin_mouse_look(point);
                    }
                return 0;
            case WM_INPUT:
                if (looking_ && raw_mouse_registered_ && GET_RAWINPUT_CODE_WPARAM(wparam) == RIM_INPUT)
                {
                    read_raw_mouse(reinterpret_cast <HRAWINPUT>(lparam));
                }
                // Foreground raw messages need the normal window-procedure cleanup.
                return DefWindowProcW(window_, message, wparam, lparam);
            case WM_MOUSEMOVE:
                if (!track_mouse_)
                    {
                    TRACKMOUSEEVENT track{.cbSize = static_cast <DWORD>(sizeof(TRACKMOUSEEVENT)), .dwFlags = TME_LEAVE, .hwndTrack = window_, .dwHoverTime = 0U};
                    track_mouse_ = TrackMouseEvent(&track) != FALSE;
                    }
                if (!looking_ && !dragging_)
                    {
                    route(PointerMove);
                    }
                if (looking_ && !raw_mouse_registered_)
                    {
                    add_mouse_delta({.x = point . x - mouse_ . x, .y = point . y - mouse_ . y});
                    mouse_ = point;
                    }
                if (dragging_)
                    {
                    if (!pointer_events_ . empty() && pointer_events_ . back() . phase == PointerPhase::Drag)
                        {
                        pointer_events_ . back() . point = point;
                        }
                    else
                        {
                        pointer_events_ . push_back({.phase = PointerPhase::Drag, .point = point});
                        }
                    }
                return 0;
            case WM_RBUTTONUP:
                if (looking_)
                    {
                    end_mouse_look();
                    release_pointer_capture(window_);
                    }
                else
                    {
                    route(PointerUp, Right);
                    }
                return 0;
            case WM_LBUTTONDBLCLK:
            case WM_LBUTTONDOWN:
                if (looking_)
                    {
                    return 0;
                    }
                if (GetForegroundWindow() == window_)
                    {
                    static_cast <void>(SetFocus(window_));
                    }
                if (route(PointerDown, Left, message == WM_LBUTTONDBLCLK ? 2U : 1U) || !over_scene())
                    {
                    scene_focused_ = false;
                    return 0;
                    }
                if (GetForegroundWindow() == window_ && !acquire_pointer_capture(window_))
                    {
                    return 0;
                    }
                focus_scene();
                dragging_ = true;
                pointer_events_ . push_back({.phase = PointerPhase::Press, .point = point});
                return 0;
            case WM_LBUTTONUP:
                if (std::exchange(dragging_, false))
                    {
                    pointer_events_ . push_back({.phase = PointerPhase::Release, .point = point});
                    release_pointer_capture(window_);
                    }
                else
                    {
                    route(PointerUp, Left);
                    }
                return 0;
            case WM_CAPTURECHANGED:
                if (looking_ || dragging_ || ui_capture_)
                    {
                    cancel_pointer_interaction();
                    }
                return 0;
            case WM_KILLFOCUS:
                ime_composing_ = false;
                lead_surrogate_ = L'\0';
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
