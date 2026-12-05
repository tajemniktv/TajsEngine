#pragma once

#include "editor/editor_commands.h"
#include "engine/scene/document.h"

#include <windows.h>

#include <functional>
#include <span>

namespace tajs::editor {

class Outliner {
public:
    static constexpr int directional_light = -2;
    using Perform = std::function<void(Action, int, scene::EntityId)>;

    ~Outliner();
    void open(HWND parent, HFONT body, HFONT heading, Perform perform);
    void close();
    void layout(RECT bounds);
    void set_scene(const scene::SceneDocument &document, std::span<const std::uint8_t> hidden, bool sun_hidden);
    void set_selection(scene::EntityId entity, bool sun);
    void focus_search() const;
    bool command(unsigned id, unsigned notice);
    bool paint_row(const DRAWITEMSTRUCT &item) const;
    void paint_header(HDC dc) const;

private:
    struct Row {
        int object;
        scene::EntityId entity;
        unsigned depth;
        std::wstring name;
        std::wstring_view glyph;
        bool hidden;
    };

    void refresh(bool preserve_scroll);
    void sync_selection() const;
    void context_menu(Row row, POINT anchor);
    const Row *row_at(int index) const;
    static LRESULT CALLBACK list_message(HWND list, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR);

    HWND parent_ = nullptr;
    HWND list_ = nullptr;
    HWND search_ = nullptr;
    HFONT body_ = nullptr;
    HFONT heading_ = nullptr;
    RECT bounds_{};
    Perform perform_;
    std::vector<Row> rows_;
    std::vector<std::size_t> visible_rows_;
    scene::EntityId selected_entity_ = 0;
    bool selected_sun_ = false;
};

} // namespace tajs::editor
