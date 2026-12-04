#include "editor/workspace.h"

#include <algorithm>

namespace tajs::editor {

WorkspaceLayout workspace_layout(RECT client, const WorkspacePreferences &preferences, bool focus_viewport) {
    using Layout = WorkspaceLayout;
    Layout result;
    const bool show_outliner = !focus_viewport && preferences.outliner_visible;
    const bool show_details = !focus_viewport && preferences.details_visible;
    const int available = client.right - 2 * Layout::gap;
    const int outliner_min = show_outliner ? Layout::minimum_outliner + Layout::gap : 0;
    const int details_min = show_details ? Layout::minimum_details + Layout::gap : 0;
    const int spare = std::max(0, available - outliner_min - details_min - Layout::minimum_viewport_width);
    const int outliner_extra = show_outliner ? std::max(0, preferences.outliner_width - Layout::minimum_outliner) : 0;
    const int details_extra = show_details ? std::max(0, preferences.details_width - Layout::minimum_details) : 0;
    const int extra = outliner_extra + details_extra;
    const int used = std::min(extra, spare);
    const int outliner_share = extra > 0 ? used * outliner_extra / extra : 0;
    const int outliner_width = outliner_min + outliner_share;
    const int details_width = details_min + used - outliner_share;

    const int top = Layout::toolbar_height;
    const int bottom = static_cast<int>(client.bottom) - Layout::status_height - Layout::gap;
    const int left = Layout::gap;
    const int right = static_cast<int>(client.right) - Layout::gap;
    int viewport_left = left;
    int viewport_right = right;
    const auto dock = [&](int width, bool on_right, RECT &pane, RECT &splitter) {
        if (width == 0) {
            return;
        }
        if (on_right) {
            viewport_right -= width;
            pane = {viewport_right + Layout::gap, top, right, bottom};
            splitter = {viewport_right, top, pane.left, bottom};
        } else {
            viewport_left += width;
            pane = {left, top, viewport_left - Layout::gap, bottom};
            splitter = {pane.right, top, viewport_left, bottom};
        }
    };
    dock(outliner_width, preferences.swap_sides, result.outliner, result.outliner_splitter);
    dock(details_width, !preferences.swap_sides, result.details, result.details_splitter);

    int view_end = bottom;
    if (!focus_viewport && preferences.assets_visible) {
        const int maximum = std::max(Layout::minimum_assets, bottom - top - Layout::viewport_bar_height - Layout::viewport_footer_height -
                                     Layout::minimum_viewport_height - Layout::gap);
        const int height = std::clamp(preferences.assets_height, Layout::minimum_assets, maximum);
        result.assets = {viewport_left, bottom - height, viewport_right, bottom};
        view_end = result.assets.top - Layout::gap;
        result.assets_splitter = {viewport_left, view_end, viewport_right, result.assets.top};
    }
    result.view_header = {viewport_left, top, viewport_right, top + Layout::viewport_bar_height};
    result.viewport = {viewport_left, result.view_header.bottom, viewport_right, view_end - Layout::viewport_footer_height};
    result.view_footer = {viewport_left, result.viewport.bottom, viewport_right, view_end};
    return result;
}

void Workspace::show_layout_menu() {
    enum MenuItem { scene_layout = 1, render_layout, outliner, details, content, swap, reset };
    const HMENU menu = CreatePopupMenu();
    const auto item = [&](MenuItem id, const wchar_t *label, bool checked = false) {
        AppendMenuW(menu, MF_STRING | (checked ? MF_CHECKED : 0), id, label);
    };
    item(scene_layout, L"Scene editing");
    item(render_layout, L"Rendering");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    item(outliner, L"Outliner", layout_preferences_.outliner_visible);
    item(details, L"Details / Scene settings", layout_preferences_.details_visible);
    item(content, L"Content drawer\tCtrl+Space", layout_preferences_.assets_visible);
    item(swap, L"Swap left and right docks", layout_preferences_.swap_sides);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    item(reset, L"Reset layout");
    RECT anchor{};
    GetWindowRect(button_handle(Action::LayoutMenu), &anchor);
    const auto chosen = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, anchor.left, anchor.bottom,
                                       0, window_.handle(), nullptr);
    DestroyMenu(menu);
    auto preferences = layout_preferences_;
    switch (chosen) {
        case scene_layout:
        case render_layout:
            preferences.outliner_visible = chosen == scene_layout;
            preferences.details_visible = true;
            preferences.assets_visible = false;
            preferences.scene_settings = chosen == render_layout;
            break;
        case outliner: preferences.outliner_visible = !preferences.outliner_visible; break;
        case details: preferences.details_visible = !preferences.details_visible; break;
        case content: preferences.assets_visible = !preferences.assets_visible; break;
        case swap: preferences.swap_sides = !preferences.swap_sides; break;
        case reset: preferences = {}; break;
        default: return;
    }
    focus_viewport_ = false;
    apply_layout(preferences);
}

void Workspace::restore_layout(WorkspacePreferences preferences) {
    layout_preferences_ = preferences;
    panel_ = preferences.scene_settings ? Panel::SceneSettings : Panel::Inspector;
    layout();
    sync_panels();
    sync_asset_browser();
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
    auto preferences = layout_preferences_;
    preferences.outliner_visible = true;
    focus_viewport_ = false;
    apply_layout(preferences);
    SetFocus(outliner_search_);
    SendMessageW(outliner_search_, EM_SETSEL, 0, -1);
}

Workspace::Splitter Workspace::splitter_at(POINT point) const {
    if (PtInRect(&regions_.outliner_splitter, point)) {
        return Splitter::Outliner;
    }
    if (PtInRect(&regions_.details_splitter, point)) {
        return Splitter::Details;
    }
    if (PtInRect(&regions_.assets_splitter, point)) {
        return Splitter::Assets;
    }
    return Splitter::None;
}

void Workspace::update_splitter(POINT point) {
    RECT client{};
    GetClientRect(window_.handle(), &client);
    InvalidateRect(window_.handle(), &drag_guide_, FALSE);
    drag_preferences_ = layout_preferences_;
    const int dx = point.x - drag_origin_.x;
    if (dragging_ == Splitter::Assets) {
        const int height = regions_.assets.bottom - regions_.assets.top + drag_origin_.y - point.y;
        drag_preferences_.assets_height = std::clamp(height, WorkspaceLayout::minimum_assets, 4096);
    } else if (dragging_ == Splitter::Outliner) {
        const int width = regions_.outliner.right - regions_.outliner.left + (layout_preferences_.swap_sides ? -dx : dx);
        drag_preferences_.outliner_width = std::clamp(width, WorkspaceLayout::minimum_outliner, 4096);
    } else {
        const int width = regions_.details.right - regions_.details.left + (layout_preferences_.swap_sides ? dx : -dx);
        drag_preferences_.details_width = std::clamp(width, WorkspaceLayout::minimum_details, 4096);
    }
    const auto next = workspace_layout(client, drag_preferences_, false);
    drag_guide_ = dragging_ == Splitter::Assets ? next.assets_splitter :
                  dragging_ == Splitter::Outliner ? next.outliner_splitter : next.details_splitter;
    InflateRect(&drag_guide_, dragging_ == Splitter::Assets ? 0 : -2, dragging_ == Splitter::Assets ? -2 : 0);
    InvalidateRect(window_.handle(), &drag_guide_, FALSE);
}

void Workspace::show_asset_browser(bool visible) {
    auto preferences = layout_preferences_;
    preferences.assets_visible = visible;
    if (visible) {
        focus_viewport_ = false;
    }
    apply_layout(preferences);
}

void Workspace::toggle_asset_browser() {
    show_asset_browser(focus_viewport_ || !layout_preferences_.assets_visible);
}

} // namespace tajs::editor
