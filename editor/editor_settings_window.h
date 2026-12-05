#pragma once

#include "editor/render_preferences.h"

#include <windows.h>

#include <functional>

namespace tajs::editor {

class EditorSettingsWindow {
public:
    ~EditorSettingsWindow();
    EditorSettingsWindow() = default;
    EditorSettingsWindow(const EditorSettingsWindow &) = delete;
    EditorSettingsWindow &operator=(const EditorSettingsWindow &) = delete;

    void show(HWND owner, const EditorPreferences &preferences, std::function<void(EditorPreferences)> apply);

private:
    static LRESULT CALLBACK procedure(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);
    LRESULT message(UINT message, WPARAM wparam, LPARAM lparam);
    void fill(const EditorPreferences &preferences);
    EditorPreferences read() const;

    HWND window_ = nullptr;
    HFONT body_ = nullptr;
    HFONT heading_ = nullptr;
    std::function<void(EditorPreferences)> apply_;
};

} // namespace tajs::editor
