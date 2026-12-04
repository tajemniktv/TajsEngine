#pragma once

#include <windows.h>

#include <array>
#include <filesystem>
#include <string>

namespace tajs::platform {

class Window {
public:
    explicit Window(HMENU menu);
    ~Window();
    Window(const Window &) = delete;
    Window &operator=(const Window &) = delete;

    HWND handle() const { return window_; }
    bool poll() const;
    unsigned take_command();
    bool take_key(unsigned key);
    bool take_redraw();
    bool down(int key) const;
    POINT take_mouse_delta();
    SIZE client_size() const;
    void title(const std::wstring &text) const;
    std::filesystem::path select_scene() const;
    std::filesystem::path select_capture(const std::wstring &filename) const;

private:
    static LRESULT CALLBACK procedure(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);
    LRESULT on_message(UINT message, WPARAM wparam, LPARAM lparam);
    std::filesystem::path file_dialog(bool save, const std::wstring &filename) const;

    HWND window_ = nullptr;
    std::array<bool, 256> pressed_{};
    unsigned command_ = 0;
    POINT mouse_{}, mouse_delta_{};
    bool looking_ = false;
    bool redraw_ = true;
};

} // namespace tajs::platform
