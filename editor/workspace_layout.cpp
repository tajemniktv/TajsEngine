#include "editor/workspace.h"

#include <algorithm>

namespace tajs::editor {

namespace {

struct DockPanelInfo {
    DockPanel panel;
    bool WorkspacePreferences::*visible;
    DockSide WorkspacePreferences::*side;
    int minimum_width;
    RECT WorkspaceLayout::*region;
    const wchar_t *label;
};

constexpr std::array dock_panels{
    DockPanelInfo{DockPanel::Outliner, &WorkspacePreferences::outliner_visible, &WorkspacePreferences::outliner_dock,
                  WorkspaceLayout::minimum_outliner, &WorkspaceLayout::outliner, L"Outliner"},
    DockPanelInfo{DockPanel::Details, &WorkspacePreferences::details_visible, &WorkspacePreferences::details_dock,
                  WorkspaceLayout::minimum_details, &WorkspaceLayout::details, L"Details"},
    DockPanelInfo{DockPanel::Content, &WorkspacePreferences::assets_visible, &WorkspacePreferences::content_dock,
                  WorkspaceLayout::minimum_content, &WorkspaceLayout::assets, L"Content"},
};

const DockPanelInfo &dock_panel(DockPanel panel) {
    return dock_panels[static_cast<unsigned>(panel)];
}

void reveal_dock_panel(WorkspacePreferences &preferences, DockPanel panel) {
    const auto &info = dock_panel(panel);
    preferences.*info.visible = true;
    switch (preferences.*info.side) {
        case DockSide::Left: preferences.left_dock_tab = panel; break;
        case DockSide::Right: preferences.right_dock_tab = panel; break;
        case DockSide::Bottom: preferences.output_log_visible = false; break;
    }
}

int gather_dock_panels(DockColumn &column, const WorkspacePreferences &preferences, DockSide side, DockPanel preferred) {
    int minimum = 0;
    for (const auto &info : dock_panels) {
        if (preferences.*info.visible && preferences.*info.side == side) {
            column.panels[column.count++] = info.panel;
            minimum = std::max(minimum, info.minimum_width);
        }
    }
    const auto tabs = std::span{column.panels}.first(column.count);
    if (!tabs.empty()) {
        column.active = std::ranges::find(tabs, preferred) == tabs.end() ? tabs.front() : preferred;
    }
    return minimum == 0 ? 0 : minimum + WorkspaceLayout::gap;
}

} // namespace

WorkspaceLayout workspace_layout(RECT client, const WorkspacePreferences &preferences, bool focus_viewport,
                                 bool diagnostics) {
    using Layout = WorkspaceLayout;
    Layout result;
    const int available = client.right - 2 * Layout::gap;
    const int left_min = focus_viewport ? 0 :
        gather_dock_panels(result.left_dock, preferences, DockSide::Left, preferences.left_dock_tab);
    const int right_min = focus_viewport ? 0 :
        gather_dock_panels(result.right_dock, preferences, DockSide::Right, preferences.right_dock_tab);
    const int spare = std::max(0, available - left_min - right_min - Layout::minimum_viewport_width);
    const int left_extra = left_min ? std::max(0, preferences.left_dock_width + Layout::gap - left_min) : 0;
    const int right_extra = right_min ? std::max(0, preferences.right_dock_width + Layout::gap - right_min) : 0;
    const int extra = left_extra + right_extra;
    const int used = std::min(extra, spare);
    const int left_share = extra > 0 ? used * left_extra / extra : 0;
    const int left_width = left_min + left_share;
    const int right_width = right_min + used - left_share;

    const int top = Layout::dock_top;
    const int bottom = static_cast<int>(client.bottom) - Layout::status_height - Layout::gap;
    const int left = Layout::gap;
    const int right = static_cast<int>(client.right) - Layout::gap;
    int viewport_left = left;
    int viewport_right = right;
    const auto dock = [&](int width, bool on_right, DockColumn &column) {
        if (width == 0) {
            return;
        }
        auto &pane = result.*dock_panel(column.active).region;
        if (on_right) {
            viewport_right -= width;
            pane = {viewport_right + Layout::gap, top, right, bottom};
            column.splitter = {viewport_right, top, pane.left, bottom};
        } else {
            viewport_left += width;
            pane = {left, top, viewport_left - Layout::gap, bottom};
            column.splitter = {pane.right, top, viewport_left, bottom};
        }
        if (column.count > 1) {
            column.tabs = {pane.left, pane.top, pane.right, pane.top + Layout::dock_tabs_height};
            pane.top = column.tabs.bottom;
        }
    };
    dock(left_width, false, result.left_dock);
    dock(right_width, true, result.right_dock);

    int view_end = bottom;
    const bool content_drawer = preferences.assets_visible && preferences.content_dock == DockSide::Bottom;
    if (!focus_viewport && (content_drawer || preferences.output_log_visible || diagnostics)) {
        const bool log = preferences.output_log_visible;
        const int minimum = log || diagnostics ? Layout::minimum_output_log : Layout::minimum_assets;
        const int maximum = std::max(minimum, bottom - top - Layout::viewport_bar_height - Layout::viewport_footer_height -
                                     Layout::minimum_viewport_height - Layout::gap - Layout::drawer_tab_height);
        const int height = std::clamp(log || diagnostics ? preferences.output_log_height : preferences.assets_height,
                                      minimum, maximum);
        auto &drawer = log ? result.output_log : diagnostics ? result.diagnostics : result.assets;
        const bool under_outliner = !IsRectEmpty(&result.outliner) && result.outliner.right < viewport_left;
        drawer = {under_outliner ? left : viewport_left, bottom - height, viewport_right, bottom};
        result.drawer_tabs = {drawer.left, drawer.top - Layout::drawer_tab_height, viewport_right, drawer.top};
        view_end = result.drawer_tabs.top - Layout::gap;
        result.drawer_splitter = {drawer.left, view_end, viewport_right, result.drawer_tabs.top};
        if (under_outliner) {
            result.outliner.bottom = view_end;
            result.left_dock.splitter.bottom = view_end;
        }
    } else if (!focus_viewport) {
        result.drawer_tabs = {viewport_left, bottom - Layout::drawer_tab_height, viewport_right, bottom};
        view_end = result.drawer_tabs.top - Layout::gap;
    }
    result.view_header = {viewport_left, top, viewport_right, top + Layout::viewport_bar_height};
    const int footer_top = view_end - Layout::viewport_footer_height;
    result.viewport = {viewport_left + Layout::viewport_inset, result.view_header.bottom,
                       viewport_right - Layout::viewport_inset, footer_top};
    result.view_footer = {viewport_left, footer_top, viewport_right, view_end};
    return result;
}

void Workspace::show_layout_menu() {
    enum MenuItem { scene_layout = 1, render_layout, log, reset, panel_first };
    const HMENU menu = CreatePopupMenu();
    const auto item = [&](MenuItem id, const wchar_t *label, bool checked = false) {
        AppendMenuW(menu, MF_STRING | (checked ? MF_CHECKED : 0), id, label);
    };
    item(scene_layout, L"Scene editing");
    item(render_layout, L"Rendering");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    for (const auto &info : dock_panels) {
        const auto panel = CreatePopupMenu();
        const unsigned command = panel_first + 4 * static_cast<unsigned>(info.panel);
        const DockSide side = layout_preferences_.*info.side;
        const std::array labels{L"Dock left", L"Dock right", L"Dock bottom"};
        AppendMenuW(panel, MF_STRING | (layout_preferences_.*info.visible ? MF_CHECKED : 0), command, L"Show panel");
        AppendMenuW(panel, MF_SEPARATOR, 0, nullptr);
        for (unsigned index = 0; index < (info.panel == DockPanel::Content ? 3u : 2u); ++index) {
            AppendMenuW(panel, MF_STRING | (static_cast<unsigned>(side) == index ? MF_CHECKED : 0),
                        command + 1 + index, labels[index]);
        }
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(panel), info.label);
    }
    item(log, command_menu_label(Action::ToggleOutputLog).c_str(), layout_preferences_.output_log_visible);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    item(reset, L"Reset layout");
    RECT anchor{};
    GetWindowRect(button_handle(Action::LayoutMenu), &anchor);
    const auto chosen = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, anchor.left, anchor.bottom,
                                       0, window_.handle(), nullptr);
    DestroyMenu(menu);
    auto preferences = layout_preferences_;
    if (chosen >= panel_first) {
        const unsigned offset = chosen - panel_first;
        const auto panel = static_cast<DockPanel>(offset / 4);
        const auto &info = dock_panel(panel);
        const unsigned placement = offset % 4;
        if (placement == 0 && preferences.*info.visible) {
            preferences.*info.visible = false;
        } else {
            if (placement != 0) {
                preferences.*info.side = static_cast<DockSide>(placement - 1);
            }
            reveal_dock_panel(preferences, panel);
            if (panel == DockPanel::Content && preferences.content_dock == DockSide::Bottom) {
                diagnostics_visible_ = false;
            }
        }
        focus_viewport_ = false;
        apply_layout(preferences);
        return;
    }
    switch (chosen) {
        case scene_layout:
        case render_layout:
            preferences.outliner_visible = chosen == scene_layout;
            preferences.details_visible = true;
            preferences.assets_visible = false;
            preferences.output_log_visible = false;
            preferences.scene_settings = chosen == render_layout;
            reveal_dock_panel(preferences, DockPanel::Details);
            break;
        case log: toggle_output_log(); return;
        case reset: preferences = {}; break;
        default: return;
    }
    diagnostics_visible_ = false;
    focus_viewport_ = false;
    apply_layout(preferences);
}

void Workspace::activate_dock_panel(DockPanel panel) {
    auto preferences = layout_preferences_;
    reveal_dock_panel(preferences, panel);
    focus_viewport_ = false;
    apply_layout(preferences);
}

void Workspace::restore_layout(WorkspacePreferences preferences) {
    layout_preferences_ = preferences;
    if (preferences.scene_settings) {
        panel_ = Panel::SceneSettings;
    } else if (panel_ == Panel::SceneSettings) {
        panel_ = Panel::Inspector;
    }
    layout();
    sync_panels();
    sync_asset_browser();
    output_log_.show(!IsRectEmpty(&regions_.output_log));
    InvalidateRect(button_handle(Action::ToggleOutputLog), nullptr, FALSE);
    InvalidateRect(button_handle(Action::ToggleViewportFocus), nullptr, FALSE);
    InvalidateRect(button_handle(Action::Inspector), nullptr, FALSE);
    InvalidateRect(button_handle(Action::Settings), nullptr, FALSE);
}

void Workspace::apply_layout(WorkspacePreferences preferences) {
    if (layout_preferences_ != preferences) {
        events_.push_back({Action::SaveWorkspaceLayout});
    }
    restore_layout(preferences);
}

void Workspace::toggle_viewport_focus() {
    focus_viewport_ = !focus_viewport_;
    restore_layout(layout_preferences_);
    SetFocus(window_.viewport());
}

void Workspace::search_outliner() {
    if (IsChild(output_log_.handle(), GetFocus())) {
        SetFocus(output_log_.search_handle());
        SendMessageW(output_log_.search_handle(), EM_SETSEL, 0, -1);
        return;
    }
    activate_dock_panel(DockPanel::Outliner);
    outliner_.focus_search();
}

Workspace::Splitter Workspace::splitter_at(POINT point) const {
    if (PtInRect(&regions_.left_dock.splitter, point)) {
        return Splitter::LeftDock;
    }
    if (PtInRect(&regions_.right_dock.splitter, point)) {
        return Splitter::RightDock;
    }
    if (PtInRect(&regions_.drawer_splitter, point)) {
        return Splitter::Drawer;
    }
    return Splitter::None;
}

void Workspace::update_splitter(POINT point) {
    RECT client{};
    GetClientRect(window_.handle(), &client);
    InvalidateRect(window_.handle(), &drag_guide_, FALSE);
    drag_preferences_ = layout_preferences_;
    const int dx = point.x - drag_origin_.x;
    if (dragging_ == Splitter::Drawer) {
        const bool log = layout_preferences_.output_log_visible;
        const bool diagnostics = !IsRectEmpty(&regions_.diagnostics);
        const auto &drawer = diagnostics ? regions_.diagnostics : log ? regions_.output_log : regions_.assets;
        const int height = drawer.bottom - drawer.top + drag_origin_.y - point.y;
        if (log || diagnostics) {
            drag_preferences_.output_log_height = std::clamp(height, WorkspaceLayout::minimum_output_log, 4096);
        } else {
            drag_preferences_.assets_height = std::clamp(height, WorkspaceLayout::minimum_assets, 4096);
        }
    } else {
        const bool left = dragging_ == Splitter::LeftDock;
        const auto &column = left ? regions_.left_dock : regions_.right_dock;
        const int width = left ? column.splitter.left - WorkspaceLayout::gap + dx :
            client.right - WorkspaceLayout::gap - column.splitter.right - dx;
        auto &preferred_width = left ? drag_preferences_.left_dock_width : drag_preferences_.right_dock_width;
        preferred_width = std::clamp(width, WorkspaceLayout::minimum_outliner, 4096);
    }
    const auto next = workspace_layout(client, drag_preferences_, false, diagnostics_visible_);
    drag_guide_ = dragging_ == Splitter::Drawer ? next.drawer_splitter :
                  dragging_ == Splitter::LeftDock ? next.left_dock.splitter : next.right_dock.splitter;
    InflateRect(&drag_guide_, dragging_ == Splitter::Drawer ? 0 : -2, dragging_ == Splitter::Drawer ? -2 : 0);
    InvalidateRect(window_.handle(), &drag_guide_, FALSE);
}

void Workspace::show_asset_browser(bool visible) {
    if (visible) {
        if (layout_preferences_.content_dock == DockSide::Bottom) {
            diagnostics_visible_ = false;
        }
        activate_dock_panel(DockPanel::Content);
    } else {
        auto preferences = layout_preferences_;
        preferences.assets_visible = false;
        apply_layout(preferences);
    }
}

void Workspace::toggle_asset_browser() {
    show_asset_browser(IsRectEmpty(&regions_.assets));
}

void Workspace::toggle_output_log() {
    auto preferences = layout_preferences_;
    diagnostics_visible_ = false;
    preferences.output_log_visible = focus_viewport_ || !preferences.output_log_visible;
    if (preferences.output_log_visible && preferences.content_dock == DockSide::Bottom) {
        preferences.assets_visible = false;
    }
    const bool log_focused = IsChild(output_log_.handle(), GetFocus());
    focus_viewport_ = false;
    apply_layout(preferences);
    if (preferences.output_log_visible) {
        SetFocus(output_log_.search_handle());
    } else if (log_focused) {
        SetFocus(window_.viewport());
    }
}

void Workspace::toggle_diagnostics() {
    auto preferences = layout_preferences_;
    diagnostics_visible_ = focus_viewport_ || !diagnostics_visible_;
    if (diagnostics_visible_) {
        preferences.output_log_visible = false;
        if (preferences.content_dock == DockSide::Bottom) {
            preferences.assets_visible = false;
        }
    }
    focus_viewport_ = false;
    apply_layout(preferences);
}

} // namespace tajs::editor
