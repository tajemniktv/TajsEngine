#pragma once

#include <windows.h>

#include <filesystem>

namespace tajs::application {
std::filesystem::path select_project();

class EditorStartupWindow {
public:
    explicit EditorStartupWindow();
    ~EditorStartupWindow();
    EditorStartupWindow(EditorStartupWindow const&) = delete;
    EditorStartupWindow& operator=(EditorStartupWindow const&) = delete;

    void show_stage(wchar_t const* stage);
    void close();

private:
    HWND window_{};
};
} // namespace tajs::application
