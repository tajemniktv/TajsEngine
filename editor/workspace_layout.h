#pragma once

#include "editor/render_preferences.h"

#include <windows.h>

#include <array>
#include <bitset>
#include <optional>

namespace tajs::editor {
struct DockColumn {
    RECT                     tabs{};
    RECT                     splitter{};
    std::array<DockPanel, 5> panels{};
    unsigned                 count = 0;
    std::optional<DockPanel> active;
};

struct WorkspaceChromeMetrics {
    int title_height = 44;
    int document_tabs_height = 42;
    int dock_tabs_height = 32;
    int drawer_tab_height = 35;
    int status_height = 27;
    int gap = 7;

    [[nodiscard]] constexpr int dock_top() const noexcept { return title_height + document_tabs_height; }
    bool operator==(WorkspaceChromeMetrics const&) const = default;
};

struct WorkspaceLayout {
    static constexpr int title_height = 44;
    static constexpr int toolbar_height = title_height;
    static constexpr int document_tabs_height = 42;
    static constexpr int dock_top = toolbar_height + document_tabs_height;
    static constexpr int viewport_inset = 4;
    static constexpr int status_height = 27;
    static constexpr int drawer_tab_height = 35;
    static constexpr int gap = 7;
    static constexpr int minimum_outliner = 182;
    static constexpr int minimum_details = 286;
    static constexpr int minimum_content = 210;
    static constexpr int minimum_drawer = 150;
    static constexpr int minimum_viewport_width = 380;
    static constexpr int minimum_viewport_height = 250;
    static constexpr int dock_tabs_height = 32;

    RECT       outliner{};
    RECT       details{};
    RECT       viewport_frame{};
    RECT       viewport{};
    RECT       assets{};
    RECT       output_log{};
    RECT       diagnostics{};
    DockColumn left_dock{};
    DockColumn right_dock{};
    DockColumn bottom_dock{};
};

WorkspaceLayout workspace_layout(RECT client, WorkspacePreferences const& preferences, bool focus_viewport, std::bitset<5> floating = {},
                                 int top = WorkspaceLayout::dock_top, WorkspaceChromeMetrics metrics = {});
DockSide dock_panel_side(WorkspacePreferences const& preferences, DockPanel panel);
void set_panel_visible(WorkspacePreferences& preferences, DockPanel panel, bool visible);
void select_dock_panel(WorkspacePreferences& preferences, DockPanel panel, std::optional<DockSide> side = {});
RECT const& dock_panel_region(WorkspaceLayout const& layout, DockPanel panel);
void move_dock_tab_before(WorkspacePreferences& preferences, DockPanel panel, DockPanel before);
} // namespace tajs::editor
