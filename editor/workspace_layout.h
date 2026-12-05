#pragma once

#include "editor/render_preferences.h"

#include <windows.h>

#include <array>

namespace tajs::editor
    {
    struct DockColumn
        {
        RECT                      tabs{};
        RECT                      splitter{};
        std::array <DockPanel, 3> panels{};
        unsigned                  count  = 0;
        DockPanel                 active = DockPanel::Outliner;
        };

    struct WorkspaceLayout
        {
        static constexpr int title_height            = 44;
        static constexpr int toolbar_height          = title_height;
        static constexpr int scene_tabs_height       = 42;
        static constexpr int dock_top                = toolbar_height + scene_tabs_height;
        static constexpr int viewport_inset          = 4;
        static constexpr int status_height           = 27;
        static constexpr int drawer_tab_height       = 35;
        static constexpr int gap                     = 7;
        static constexpr int minimum_outliner        = 182;
        static constexpr int minimum_details         = 286;
        static constexpr int minimum_content         = 210;
        static constexpr int minimum_assets          = 124;
        static constexpr int minimum_output_log      = 150;
        static constexpr int minimum_viewport_width  = 380;
        static constexpr int minimum_viewport_height = 250;
        static constexpr int dock_tabs_height        = 32;

        RECT       outliner{};
        RECT       details{};
        RECT       viewport_frame{};
        RECT       viewport{};
        RECT       assets{};
        RECT       output_log{};
        RECT       diagnostics{};
        RECT       drawer_tabs{};
        DockColumn left_dock{};
        DockColumn right_dock{};
        RECT       drawer_splitter{};
        };

    WorkspaceLayout workspace_layout(
            RECT                         client,
            const WorkspacePreferences & preferences,
            bool                         focus_viewport,
            bool                         diagnostics = false
            );
    } // namespace tajs::editor
