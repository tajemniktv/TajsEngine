#pragma once

#include "editor/render_preferences.h"

#include <windows.h>

namespace tajs::editor {

struct WorkspaceLayout {
    static constexpr int toolbar_height = 52;
    static constexpr int viewport_bar_height = 40;
    static constexpr int viewport_footer_height = 53;
    static constexpr int status_height = 27;
    static constexpr int gap = 7;
    static constexpr int minimum_outliner = 182;
    static constexpr int minimum_details = 286;
    static constexpr int minimum_assets = 124;
    static constexpr int minimum_viewport_width = 380;
    static constexpr int minimum_viewport_height = 250;

    RECT outliner{};
    RECT details{};
    RECT view_header{};
    RECT viewport{};
    RECT view_footer{};
    RECT assets{};
    RECT outliner_splitter{};
    RECT details_splitter{};
    RECT assets_splitter{};
};

WorkspaceLayout workspace_layout(RECT client, const WorkspacePreferences &preferences, bool focus_viewport);

} // namespace tajs::editor
