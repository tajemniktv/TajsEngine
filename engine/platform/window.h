#pragma once

#include <windows.h>

#include <array>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace tajs::platform {

enum class PointerPhase { Press, Drag, Release, Cancel };

struct PointerEvent {
    PointerPhase phase;
    POINT point;
};

class Window {
public:
    explicit Window(HMENU menu);
    ~Window();
    Window(const Window &) = delete;
    Window &operator=(const Window &) = delete;

    HWND handle() const { return window_; }
    HWND viewport() const { return viewport_; }
    void show() const;
    using Handler = std::function<std::optional<LRESULT>(UINT, WPARAM, LPARAM)>;
    void set_handler(Handler handler);
    void use_client_caption(int height);
    void set_shortcuts(std::span<ACCEL> shortcuts);
    bool poll() const;
    bool take_key(unsigned key);
    bool take_redraw();
    bool down(int key) const;
    POINT take_mouse_delta();
    std::vector<PointerEvent> take_pointer_events();
    SIZE viewport_size() const;
    void title(const std::wstring &text) const;
    std::filesystem::path select_scene() const;
    std::filesystem::path select_mesh_asset() const;
    std::filesystem::path select_material_texture() const;
    void wait_for_events(DWORD timeout = INFINITE) const;
    std::filesystem::path select_scene_destination(const std::wstring &filename) const;
    std::filesystem::path select_project_destination(const std::wstring &filename) const;
    std::filesystem::path select_environment() const;
    std::filesystem::path select_capture(const std::wstring &filename) const;

private:
    static LRESULT CALLBACK procedure(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);
    static LRESULT CALLBACK viewport_procedure(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);
    LRESULT on_message(UINT message, WPARAM wparam, LPARAM lparam);
    LRESULT on_viewport_message(UINT message, WPARAM wparam, LPARAM lparam);
    void begin_mouse_look(POINT position);
    void end_mouse_look();
    void read_raw_mouse(HRAWINPUT input);
    void add_mouse_delta(POINT delta);
    void cancel_pointer_interaction();
    std::filesystem::path file_dialog(bool save, const wchar_t *filter, const wchar_t *extension,
                                      const std::wstring &filename) const;

    HWND window_ = nullptr;
    HWND viewport_ = nullptr;
    int caption_height_ = 0;
    Handler handler_;
    HACCEL shortcuts_ = nullptr;
    std::array<bool, 256> pressed_{};
    std::vector<PointerEvent> pointer_events_;
    POINT mouse_{}, mouse_delta_{};
    struct AbsoluteMouseSample {
        HANDLE device;
        POINT position;
    };
    std::optional<AbsoluteMouseSample> absolute_mouse_;
    bool raw_mouse_registered_ = false;
    bool looking_ = false;
    bool dragging_ = false;
    bool redraw_ = true;
};

} // namespace tajs::platform
