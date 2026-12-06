#pragma once

#include "editor/editor_commands.h"

#include <windows.h>

#include <vector>

namespace tajs::editor
    {
    struct ViewportShortcut
        {
        Action            action;
        unsigned          key;
        std::wstring_view label;
        };

    std::span <ViewportShortcut const> viewport_shortcuts();
    std::vector <ACCEL>                editor_accelerators();
    std::wstring_view                  shortcut_label(Action action);
    } // namespace tajs::editor
