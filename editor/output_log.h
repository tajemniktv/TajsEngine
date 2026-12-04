#pragma once

#include "engine/core/log.h"

#include <windows.h>

namespace tajs::editor {

class OutputLog {
public:
    ~OutputLog();
    void create(HWND parent, HFONT body, HFONT heading);
    void close();
    HWND handle() const { return window_; }
    HWND search_handle() const { return search_; }
    void show(bool visible);

private:
    struct Row {
        std::uint64_t sequence;
        core::LogLevel level;
        std::wstring time;
        std::wstring subsystem;
        std::wstring message;
        std::wstring display;
    };

    struct ScrollAnchor {
        std::uint64_t top = 0;
        std::uint64_t selection = 0;
    };

    void resize();
    void refresh();
    void rebuild_subsystems();
    ScrollAnchor anchor() const;
    void filter(ScrollAnchor previous);
    void resize_columns();
    void follow_newest();
    void copy_selection();
    void clear_view();
    void paint_control(const DRAWITEMSTRUCT &item) const;
    LRESULT notify(NMHDR &header);
    LRESULT message(HWND window, UINT type, WPARAM wparam, LPARAM lparam);
    static LRESULT CALLBACK procedure(HWND window, UINT type, WPARAM wparam, LPARAM lparam);
    static LRESULT CALLBACK list_input(HWND window, UINT type, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR context);

    HWND window_ = nullptr;
    HWND severity_ = nullptr;
    HWND subsystem_ = nullptr;
    HWND search_ = nullptr;
    HWND list_ = nullptr;
    HWND copy_ = nullptr;
    HWND clear_ = nullptr;
    HWND follow_ = nullptr;
    HFONT body_ = nullptr;
    HFONT heading_ = nullptr;
    std::uint64_t revision_ = 0;
    std::uint64_t clear_through_ = 0;
    std::vector<Row> rows_;
    std::vector<std::size_t> visible_rows_;
    std::vector<std::wstring> subsystems_;
    int message_width_ = 0;
    bool following_ = true;
    bool visible_ = false;
};

} // namespace tajs::editor
