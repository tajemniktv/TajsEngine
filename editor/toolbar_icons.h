#pragma once

#include "editor/editor_commands.h"
#include "editor/editor_theme.h"

namespace tajs::editor {

class ToolbarIcons {
public:
    ~ToolbarIcons();
    void open(HWND parent, HFONT font);
    void close();
    void track(HWND button, Action action) const;
    bool paint(const DRAWITEMSTRUCT &item, Action action, theme::ButtonStyle style) const;

private:
    HWND tooltip_ = nullptr;
    HFONT font_ = nullptr;
};

} // namespace tajs::editor
