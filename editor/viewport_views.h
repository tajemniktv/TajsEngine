#pragma once

#include "engine/renderer/frame/frame_options.h"

#include <windows.h>

#include <functional>
#include <string_view>
#include <vector>

namespace tajs::editor {

enum class ViewGroup { Scene, Lighting, Geometry, Materials };

struct ViewInfo {
    renderer::Output output;
    ViewGroup group;
    std::wstring_view summary;
    std::wstring_view legend;
    std::wstring_view keywords;
};

const ViewInfo &view_info(renderer::Output output);
int view_shortcut(renderer::Output output);

class ViewPicker {
public:
    ~ViewPicker();
    void show(HWND owner, HWND anchor, HFONT body, HFONT heading, renderer::Output output,
              std::function<void(renderer::Output)> choose, std::function<void()> escape);
    void close();

private:
    struct Row {
        std::wstring_view name;
        const ViewInfo *view = nullptr;
    };

    void filter();
    void move(int direction);
    void choose(int row);
    void handle_escape();
    int row_at(LPARAM point) const;
    int selected() const;
    void draw_row(const DRAWITEMSTRUCT &item) const;
    LRESULT message(HWND window, UINT type, WPARAM wparam, LPARAM lparam);
    static LRESULT CALLBACK procedure(HWND window, UINT type, WPARAM wparam, LPARAM lparam);
    static LRESULT CALLBACK input(HWND window, UINT type, WPARAM wparam, LPARAM lparam,
                                  UINT_PTR id, DWORD_PTR context);

    HWND window_ = nullptr;
    HWND search_ = nullptr;
    HWND list_ = nullptr;
    HFONT body_ = nullptr;
    HFONT heading_ = nullptr;
    RECT description_{};
    renderer::Output active_ = renderer::Output::Lighting;
    std::vector<Row> rows_;
    std::function<void(renderer::Output)> choose_;
    std::function<void()> escape_;
};

} // namespace tajs::editor
