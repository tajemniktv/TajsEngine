#pragma once

#include "engine/core/input_event.h"

#include <windows.h>

#include <array>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tajs::platform {
[[nodiscard]] std::filesystem::path select_project_descriptor(HWND owner, bool save, std::wstring const& filename = {});

// Standard Win32 dialog controls and dialog-unit layout used by CPU-only hosts.
enum class DialogControlClass : WORD { Button = 0x80, Edit = 0x81, Static = 0x82, ListBox = 0x83 };
struct DialogControl {
    DialogControlClass type;
    WORD               id;
    DWORD              style;
    WORD               x, y, width, height;
    std::wstring_view  title;
};
[[nodiscard]] std::vector<DWORD> dialog_template(std::wstring_view title, DWORD style, WORD width, WORD height,
                                                 std::span<DialogControl const> controls);

enum class PointerPhase { Press, Drag, Release, Cancel };

struct PointerEvent {
    PointerPhase phase;
    POINT        point;
};

class Window {
public:
    explicit Window(HMENU menu, HWND owner = nullptr, std::optional<SIZE> initial_client_pixels = std::nullopt);
    ~Window();
    Window(Window const&) = delete;
    Window& operator=(Window const&) = delete;

    [[nodiscard]] HWND handle() const { return window_; }
    void show(bool activate = true) const;
    void hide() const;
    void set_enabled(bool enabled) const;
    void set_quit_on_destroy(bool enabled) { quit_on_destroy_ = enabled; }
    using Handler = std::function<std::optional<LRESULT>(UINT, WPARAM, LPARAM)>;
    void set_handler(Handler handler);
    using PointTest = std::function<bool(POINT)>;
    using UiHandler = std::function<bool(core::InputEvent const&)>;
    using CaretQuery = std::function<std::optional<core::Rect>()>;
    using MoveCompleted = std::function<void(core::Point screen)>;
    using MovePreview = std::function<void(std::optional<core::Point> screen)>;
    void use_client_caption(PointTest draggable, PointTest maximize_button);
    void set_move_completed(MoveCompleted callback);
    void set_move_preview(MovePreview callback);
    void place_near(core::Point screen) const;
    void center_compact(SIZE client_dips) const;
    [[nodiscard]] std::optional<core::Point> screen_point(core::Point dip) const;
    [[nodiscard]] std::optional<core::Point> client_point(core::Point screen) const;
    void set_ui_input(UiHandler input, PointTest scene_hit, CaretQuery caret);
    void set_ui_capture(bool capture);
    void set_ui_cursor(core::Cursor cursor);
    using FileDrop = std::function<void(POINT, std::vector<std::filesystem::path>)>;
    void set_file_drop_handler(FileDrop handler);
    void set_scene_region(RECT const region) { scene_region_ = region; }
    void focus_scene() { scene_focused_ = true; }
    void suspend_scene_input();
    void set_shortcuts(std::span<ACCEL> shortcuts);
    [[nodiscard]] bool poll() const;
    bool take_key(unsigned key);
    bool take_redraw();
    [[nodiscard]] bool down(int key) const;
    POINT take_mouse_delta();
    std::vector<PointerEvent> take_pointer_events();
    [[nodiscard]] SIZE viewport_size() const;
    [[nodiscard]] SIZE client_size() const;
    [[nodiscard]] bool presentable() const;
    [[nodiscard]] float dpi_scale() const;
    void title(std::wstring const& text) const;
    [[nodiscard]] std::filesystem::path select_document_file() const;
    [[nodiscard]] std::filesystem::path select_mesh_asset() const;
    [[nodiscard]] std::filesystem::path select_material_texture() const;
    [[nodiscard]] std::filesystem::path select_heightmap() const;
    [[nodiscard]] std::filesystem::path select_exr_destination(std::wstring const& filename) const;
    static void wait_for_events(DWORD timeout = INFINITE);
    [[nodiscard]] std::filesystem::path select_level_destination(std::wstring const& filename) const;
    [[nodiscard]] std::filesystem::path select_project_destination(std::wstring const& filename) const;
    [[nodiscard]] std::filesystem::path select_environment() const;
    [[nodiscard]] std::filesystem::path select_capture(std::wstring const& filename) const;
    void open_document(std::filesystem::path const& path) const;

private:
    std::filesystem::path file_dialog(bool save, wchar_t const* filter, wchar_t const* extension, std::wstring const& filename) const;
    static LRESULT CALLBACK procedure(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);
    LRESULT on_message(UINT message, WPARAM wparam, LPARAM lparam);
    void begin_mouse_look(POINT position);
    void end_mouse_look();
    void read_raw_mouse(HRAWINPUT handle);
    void add_mouse_delta(POINT delta);
    void cancel_pointer_interaction();
    void cancel_window_move();
    std::optional<LRESULT> input_message(UINT message, WPARAM wparam, LPARAM lparam);

    HWND                      window_ = nullptr;
    PointTest                 caption_drag_;
    PointTest                 caption_maximize_;
    Handler                   handler_;
    UiHandler                 ui_input_;
    PointTest                 scene_hit_;
    CaretQuery                caret_;
    MoveCompleted             move_completed_;
    MovePreview               move_preview_;
    RECT                      move_start_{};
    bool                      moving_window_ = false;
    FileDrop                  file_drop_;
    RECT                      scene_region_{};
    HACCEL                    shortcuts_ = nullptr;
    std::array<bool, 256>     pressed_{};
    std::vector<PointerEvent> pointer_events_;
    POINT                     mouse_{}, mouse_delta_{};

    struct AbsoluteMouseSample {
        HANDLE device;
        POINT  position;
    };

    std::optional<AbsoluteMouseSample> absolute_mouse_;
    std::optional<RECT>                look_previous_clip_;
    std::optional<POINT>               look_cursor_position_;
    bool                               raw_mouse_registered_ = false;
    bool                               looking_ = false;
    bool                               tool_window_ = false;
    bool                               quit_on_destroy_ = true;
    bool                               dragging_ = false;
    bool                               ui_capture_ = false;
    bool                               track_mouse_ = false;
    bool                               scene_focused_ = true;
    bool                               redraw_ = true;
    bool                               ime_composing_ = false;
    core::Cursor                       ui_cursor_ = core::Cursor::Arrow;
    wchar_t                            lead_surrogate_ = 0;
};
} // namespace tajs::platform
