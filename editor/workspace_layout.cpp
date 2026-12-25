#include "editor/workspace_layout.h"

#include <algorithm>
#include <span>

namespace tajs::editor {
namespace {
struct DockPanelInfo {
    bool WorkspacePreferences::* visible;
    DockSide WorkspacePreferences::* side;
    int                              minimum_width;
    RECT WorkspaceLayout::* region;
};

constexpr std::array dock_panels{
    DockPanelInfo{&WorkspacePreferences::outliner_visible, &WorkspacePreferences::outliner_dock, WorkspaceLayout::minimum_outliner,
                  &WorkspaceLayout::outliner},
    DockPanelInfo{&WorkspacePreferences::details_visible, &WorkspacePreferences::details_dock, WorkspaceLayout::minimum_details,
                  &WorkspaceLayout::details},
    DockPanelInfo{&WorkspacePreferences::assets_visible, &WorkspacePreferences::content_dock, WorkspaceLayout::minimum_content,
                  &WorkspaceLayout::assets},
    DockPanelInfo{&WorkspacePreferences::output_log_visible, &WorkspacePreferences::output_log_dock, 250, &WorkspaceLayout::output_log},
    DockPanelInfo{&WorkspacePreferences::diagnostics_visible, &WorkspacePreferences::diagnostics_dock, 290, &WorkspaceLayout::diagnostics},
};

DockPanelInfo const& dock_panel(DockPanel panel) { return dock_panels[static_cast<unsigned>(panel)]; }

constexpr auto panel_orders = [] {
    using enum DockPanel;
    std::array<std::array<DockPanel, 5>, 120> orders{};
    std::array                                order{Outliner, Details, Content, OutputLog, Diagnostics};
    // Keep the original three-panel order indices valid.
    unsigned index = 0;
    do {
        orders[index++] = order;
    } while (std::next_permutation(order.begin(), order.begin() + 3));
    auto const legacy = std::span{orders}.first(index);
    do {
        if (std::ranges::find(legacy, order) == legacy.end()) {
            orders[index++] = order;
        }
    } while (std::next_permutation(order.begin(), order.end()));
    return orders;
}();

DockPanel& preferred_tab(WorkspacePreferences& preferences, DockSide side) {
    switch (side) {
        case DockSide::Left:
            return preferences.left_dock_tab;
        case DockSide::Right:
            return preferences.right_dock_tab;
        case DockSide::Bottom:
            return preferences.bottom_dock_tab;
    }
    return preferences.bottom_dock_tab;
}

int gather_dock_panels(DockColumn& column, WorkspacePreferences& preferences, DockSide side, std::bitset<5> floating, int gap) {
    int minimum = 0;
    for (auto const pane : panel_orders[std::min<std::size_t>(preferences.dock_tab_order, panel_orders.size() - 1)]) {
        auto const& info = dock_panel(pane);
        if (preferences.*info.side != side || floating.test(static_cast<unsigned>(pane))) {
            continue;
        }
        bool const visible = preferences.*info.visible;
        if (visible || (side == DockSide::Bottom && pane >= DockPanel::Content)) {
            column.panels[column.count++] = pane;
        }
        if (visible) {
            if (!column.active || pane == preferred_tab(preferences, side)) {
                column.active = pane;
            }
            minimum = std::max(minimum, info.minimum_width);
        }
    }
    return minimum == 0 ? 0 : minimum + gap;
}
} // namespace

DockSide dock_panel_side(WorkspacePreferences const& preferences, DockPanel panel) { return preferences.*dock_panel(panel).side; }

void set_panel_visible(WorkspacePreferences& preferences, DockPanel panel, bool visible) {
    preferences.*dock_panel(panel).visible = visible;
}

void select_dock_panel(WorkspacePreferences& preferences, DockPanel panel, std::optional<DockSide> side) {
    auto const& info = dock_panel(panel);
    auto&       location = preferences.*info.side;
    location = side.value_or(location);
    preferred_tab(preferences, location) = panel;
    set_panel_visible(preferences, panel, true);
}

RECT const& dock_panel_region(WorkspaceLayout const& layout, DockPanel panel) { return layout.*dock_panel(panel).region; }

void move_dock_tab_before(WorkspacePreferences& preferences, DockPanel panel, DockPanel before) {
    auto       order = panel_orders[std::min<std::size_t>(preferences.dock_tab_order, panel_orders.size() - 1)];
    auto const dragged = std::ranges::find(order, panel);
    auto const target = std::ranges::find(order, before);
    if (dragged < target) {
        std::rotate(dragged, dragged + 1, target);
    } else if (dragged > target) {
        std::rotate(target, dragged, dragged + 1);
    }
    preferences.dock_tab_order = static_cast<unsigned>(std::ranges::find(panel_orders, order) - panel_orders.begin());
}

WorkspaceLayout workspace_layout(RECT client, WorkspacePreferences const& preferences, bool focus_viewport, std::bitset<5> floating,
                                 int top, WorkspaceChromeMetrics metrics) {
    using Layout = WorkspaceLayout;
    Layout    result;
    int const gap = std::max(2, metrics.gap);
    int const dock_tabs_h = std::max(24, metrics.dock_tabs_height);
    int const drawer_tab_h = std::max(26, metrics.drawer_tab_height);
    int const status_h = std::max(22, metrics.status_height);
    int const available = client.right - 2 * gap;
    auto      docks = preferences;
    if (available < 810) {
        // A snapped window can fit a dock and the viewport. Share a side tab
        // strip while narrow, preserving the saved dock placements.
        auto const is_side = [](DockSide side) { return side != DockSide::Bottom; };
        auto const prefer_right = docks.details_visible && is_side(docks.details_dock);
        auto const side = prefer_right ? docks.details_dock : (is_side(docks.outliner_dock) ? docks.outliner_dock : DockSide::Right);
        for (auto const& info : dock_panels) {
            if (is_side(docks.*info.side)) {
                docks.*info.side = side;
            }
        }
        if (auto const preferred = preferred_tab(docks, side); !(docks.*dock_panel(preferred).visible)) {
            preferred_tab(docks, side) = preferred_tab(docks, side == DockSide::Left ? DockSide::Right : DockSide::Left);
        }
    }
    int const left_min = focus_viewport ? 0 : gather_dock_panels(result.left_dock, docks, DockSide::Left, floating, gap);
    int const right_min = focus_viewport ? 0 : gather_dock_panels(result.right_dock, docks, DockSide::Right, floating, gap);
    int const min_view = std::clamp(available / 2, 200, Layout::minimum_viewport_width);
    int const spare = std::max(0, available - left_min - right_min - min_view);
    int const left_extra = left_min ? std::max(0, preferences.left_dock_width + gap - left_min) : 0;
    int const right_extra = right_min ? std::max(0, preferences.right_dock_width + gap - right_min) : 0;
    int const extra = left_extra + right_extra;
    int const used = std::min(extra, spare);
    int const left_share = extra > 0 ? used * left_extra / extra : 0;
    int const dock_limit = std::max(0, available - min_view);
    int const left_width = std::min(dock_limit, left_min + left_share);
    int const right_width = std::min(dock_limit - left_width, right_min + used - left_share);

    int const  bottom = static_cast<int>(client.bottom) - status_h - gap;
    int const  left = gap;
    int const  right = static_cast<int>(client.right) - gap;
    int        viewport_left = left;
    int        viewport_right = right;
    auto const dock = [&](int const width, bool const on_right, DockColumn& column) {
        if (width == 0 || !column.active) {
            return;
        }
        auto& pane = result.*dock_panel(*column.active).region;
        if (on_right) {
            viewport_right -= width;
            pane = {.left = viewport_right + gap, .top = top, .right = right, .bottom = bottom};
            column.splitter = {.left = viewport_right, .top = top, .right = pane.left, .bottom = bottom};
        } else {
            viewport_left += width;
            pane = {.left = left, .top = top, .right = viewport_left - gap, .bottom = bottom};
            column.splitter = {.left = pane.right, .top = top, .right = viewport_left, .bottom = bottom};
        }
        column.tabs = {.left = pane.left, .top = pane.top, .right = pane.right, .bottom = pane.top + dock_tabs_h};
        pane.top = column.tabs.bottom;
    };
    dock(left_width, false, result.left_dock);
    dock(right_width, true, result.right_dock);

    int   view_end = bottom;
    auto& drawer = result.bottom_dock;
    if (!focus_viewport) {
        gather_dock_panels(drawer, docks, DockSide::Bottom, floating, gap);
    }
    if (drawer.active) {
        int const minimum = Layout::minimum_drawer;
        int const maximum =
            std::max(minimum, bottom - top - 2 * Layout::viewport_inset - Layout::minimum_viewport_height - gap - drawer_tab_h);
        int const  height = std::clamp(preferences.drawer_height, minimum, maximum);
        auto&      pane = result.*dock_panel(*drawer.active).region;
        bool const under_outliner = result.left_dock.active == DockPanel::Outliner;
        pane = {.left = under_outliner ? left : viewport_left, .top = bottom - height, .right = viewport_right, .bottom = bottom};
        drawer.tabs = {.left = pane.left, .top = pane.top - drawer_tab_h, .right = viewport_right, .bottom = pane.top};
        view_end = drawer.tabs.top - gap;
        drawer.splitter = {.left = pane.left, .top = view_end, .right = viewport_right, .bottom = drawer.tabs.top};
        if (under_outliner) {
            result.outliner.bottom = view_end;
            result.left_dock.splitter.bottom = view_end;
        }
    } else if (drawer.count != 0U) {
        drawer.tabs = {.left = viewport_left, .top = bottom - drawer_tab_h, .right = viewport_right, .bottom = bottom};
        view_end = drawer.tabs.top - gap;
    }
    result.viewport_frame = {.left = viewport_left, .top = top, .right = viewport_right, .bottom = view_end};
    result.viewport = {.left = viewport_left + Layout::viewport_inset,
                       .top = top + Layout::viewport_inset,
                       .right = viewport_right - Layout::viewport_inset,
                       .bottom = view_end - Layout::viewport_inset};
    return result;
}
} // namespace tajs::editor
