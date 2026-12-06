#include "editor/workspace_layout.h"

#include <algorithm>
#include <span>

namespace tajs::editor
    {
    namespace
        {
        struct DockPanelInfo
            {
            DockPanel                        panel;
            bool WorkspacePreferences::*     visible;
            DockSide WorkspacePreferences::* side;
            int                              minimum_width;
            RECT WorkspaceLayout::*          region;
            };

        constexpr std::array dock_panels{
                DockPanelInfo{
                .panel = DockPanel::Outliner,
                .visible = &WorkspacePreferences::outliner_visible,
                .side = &WorkspacePreferences::outliner_dock,
                .minimum_width = WorkspaceLayout::minimum_outliner,
                .region = &WorkspaceLayout::outliner
                },
                DockPanelInfo{
                .panel = DockPanel::Details,
                .visible = &WorkspacePreferences::details_visible,
                .side = &WorkspacePreferences::details_dock,
                .minimum_width = WorkspaceLayout::minimum_details,
                .region = &WorkspaceLayout::details
                },
                DockPanelInfo{
                .panel = DockPanel::Content,
                .visible = &WorkspacePreferences::assets_visible,
                .side = &WorkspacePreferences::content_dock,
                .minimum_width = WorkspaceLayout::minimum_content,
                .region = &WorkspaceLayout::assets
                },
                };

        DockPanelInfo const & dock_panel(DockPanel panel)
            {
            return dock_panels[static_cast <unsigned>(panel)];
            }

        int gather_dock_panels(DockColumn & column, WorkspacePreferences const & preferences, DockSide side, DockPanel preferred)
            {
            int minimum = 0;
            for (auto const & info : dock_panels)
                {
                if (preferences .* info . visible && preferences .* info . side == side)
                    {
                    column . panels[column . count++] = info . panel;
                    minimum                           = std::max(minimum, info . minimum_width);
                    }
                }
            if (auto const tabs = std::span{column . panels} . first(column . count); !tabs . empty())
                {
                column . active = std::ranges::find(tabs, preferred) == tabs . end() ? tabs . front() : preferred;
                }
            return minimum == 0 ? 0 : minimum + WorkspaceLayout::gap;
            }
        } // namespace

    WorkspaceLayout workspace_layout(
            RECT                         client,
            WorkspacePreferences const & preferences,
            bool                         focus_viewport,
            bool                         diagnostics
            )
        {
        using Layout = WorkspaceLayout;
        Layout    result;
        int const available = client . right - 2 * Layout::gap;
        auto      docks     = preferences;
        if (available < 810)
            {
            // A snapped window can fit a dock and the viewport. Share a tab strip
            // while the window is narrow, preserving the saved dock placements.
            auto const side       = preferences . details_visible ? preferences . details_dock : preferences . outliner_dock;
            docks . outliner_dock = docks . details_dock = side;
            if (docks . content_dock != DockSide::Bottom)
                {
                docks . content_dock = side;
                }
            }
        int const left_min = focus_viewport ?
                                 0 :
                                 gather_dock_panels(result . left_dock, docks, DockSide::Left, docks . left_dock_tab);
        int const right_min = focus_viewport ?
                                  0 :
                                  gather_dock_panels(result . right_dock, docks, DockSide::Right, docks . right_dock_tab);
        int const min_view    = std::clamp(available / 2, 200, Layout::minimum_viewport_width);
        int const spare       = std::max(0, available - left_min - right_min - min_view);
        int const left_extra  = left_min ? std::max(0, preferences . left_dock_width + Layout::gap - left_min) : 0;
        int const right_extra = right_min ? std::max(0, preferences . right_dock_width + Layout::gap - right_min) : 0;
        int const extra       = left_extra + right_extra;
        int const used        = std::min(extra, spare);
        int const left_share  = extra > 0 ? used * left_extra / extra : 0;
        int const dock_limit  = std::max(0, available - min_view);
        int const left_width  = std::min(dock_limit, left_min + left_share);
        int const right_width = std::min(dock_limit - left_width, right_min + used - left_share);

        constexpr int top         = Layout::dock_top;
        int const  bottom         = static_cast <int>(client . bottom) - Layout::status_height - Layout::gap;
        constexpr int left        = Layout::gap;
        int const  right          = static_cast <int>(client . right) - Layout::gap;
        int        viewport_left  = left;
        int        viewport_right = right;
        auto const dock           = [&](int const width, bool const on_right, DockColumn & column)
            {
            if (width == 0)
                {
                return;
                }
            auto & pane = result .* dock_panel(column . active) . region;
            if (on_right)
                {
                viewport_right    -= width;
                pane              = {.left = viewport_right + Layout::gap, .top = top, .right = right, .bottom = bottom};
                column . splitter = {.left = viewport_right, .top = top, .right = pane . left, .bottom = bottom};
                }
            else
                {
                viewport_left     += width;
                pane              = {.left = left, .top = top, .right = viewport_left - Layout::gap, .bottom = bottom};
                column . splitter = {.left = pane . right, .top = top, .right = viewport_left, .bottom = bottom};
                }
            if (column . count > 1U)
                {
                column . tabs = {.left = pane . left, .top = pane . top, .right = pane . right, .bottom = pane . top + Layout::dock_tabs_height};
                pane . top    = column . tabs . bottom;
                }
            };
        dock(left_width, false, result . left_dock);
        dock(right_width, true, result . right_dock);

        int        view_end       = bottom;
        bool const content_drawer = preferences . assets_visible && preferences . content_dock == DockSide::Bottom;
        if (!focus_viewport && (content_drawer || preferences . output_log_visible || diagnostics))
            {
            bool const log     = preferences . output_log_visible;
            int const  minimum = log || diagnostics ? Layout::minimum_output_log : Layout::minimum_assets;
            int const  maximum = std::max(
                                         minimum,
                                         bottom - top - 2 * Layout::viewport_inset -
                                         Layout::minimum_viewport_height - Layout::gap - Layout::drawer_tab_height
                                        );
            int const height = std::clamp(
                                          log || diagnostics ? preferences . output_log_height : preferences . assets_height,
                                          minimum,
                                          maximum
                                         );
            auto &     drawer         = log ? result . output_log : diagnostics ? result . diagnostics : result . assets;
            bool const under_outliner = !IsRectEmpty(&result . outliner) && result . outliner . right < viewport_left;
            drawer                    = {.left = under_outliner ? left : viewport_left, .top = bottom - height, .right = viewport_right, .bottom = bottom};
            result . drawer_tabs      = {
                    .left = drawer . left,
                    .top = drawer . top - Layout::drawer_tab_height,
                    .right = viewport_right,
                    .bottom = drawer . top
                    };
            view_end                  = result . drawer_tabs . top - Layout::gap;
            result . drawer_splitter  = {.left = drawer . left, .top = view_end, .right = viewport_right, .bottom = result . drawer_tabs . top};
            if (under_outliner)
                {
                result . outliner . bottom             = view_end;
                result . left_dock . splitter . bottom = view_end;
                }
            }
        else if (!focus_viewport)
            {
            result . drawer_tabs = {.left = viewport_left, .top = bottom - Layout::drawer_tab_height, .right = viewport_right, .bottom = bottom};
            view_end             = result . drawer_tabs . top - Layout::gap;
            }
        result . viewport_frame = {.left = viewport_left, .top = top, .right = viewport_right, .bottom = view_end};
        result . viewport       = {
                .left = viewport_left + Layout::viewport_inset,
                .top = top + Layout::viewport_inset,
                .right = viewport_right - Layout::viewport_inset,
                .bottom = view_end - Layout::viewport_inset
                };
        return result;
        }
    } // namespace tajs::editor
