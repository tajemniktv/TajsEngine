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
            const wchar_t *                  label;
            };

        constexpr std::array dock_panels{
                DockPanelInfo{
                DockPanel::Outliner,
                &WorkspacePreferences::outliner_visible,
                &WorkspacePreferences::outliner_dock,
                WorkspaceLayout::minimum_outliner,
                &WorkspaceLayout::outliner,
                L"Outliner"
                },
                DockPanelInfo{
                DockPanel::Details,
                &WorkspacePreferences::details_visible,
                &WorkspacePreferences::details_dock,
                WorkspaceLayout::minimum_details,
                &WorkspaceLayout::details,
                L"Details"
                },
                DockPanelInfo{
                DockPanel::Content,
                &WorkspacePreferences::assets_visible,
                &WorkspacePreferences::content_dock,
                WorkspaceLayout::minimum_content,
                &WorkspaceLayout::assets,
                L"Content"
                },
                };

        const DockPanelInfo & dock_panel(DockPanel panel)
            {
            return dock_panels[static_cast <unsigned>(panel)];
            }

        int gather_dock_panels(DockColumn & column, const WorkspacePreferences & preferences, DockSide side, DockPanel preferred)
            {
            int minimum = 0;
            for (const auto & info : dock_panels)
                {
                if (preferences .* info . visible && preferences .* info . side == side)
                    {
                    column . panels[column . count++] = info . panel;
                    minimum                           = std::max(minimum, info . minimum_width);
                    }
                }
            const auto tabs = std::span{column . panels} . first(column . count);
            if (!tabs . empty())
                {
                column . active = std::ranges::find(tabs, preferred) == tabs . end() ? tabs . front() : preferred;
                }
            return minimum == 0 ? 0 : minimum + WorkspaceLayout::gap;
            }
        } // namespace

    WorkspaceLayout workspace_layout(
            RECT                         client,
            const WorkspacePreferences & preferences,
            bool                         focus_viewport,
            bool                         diagnostics
            )
        {
        using Layout = WorkspaceLayout;
        Layout    result;
        const int available = client . right - 2 * Layout::gap;
        auto      docks     = preferences;
        if (available < 810)
            {
            // A snapped window can fit a dock and the viewport. Share a tab strip
            // while the window is narrow, preserving the saved dock placements.
            const auto side       = preferences . details_visible ? preferences . details_dock : preferences . outliner_dock;
            docks . outliner_dock = docks . details_dock = side;
            if (docks . content_dock != DockSide::Bottom)
                docks . content_dock = side;
            }
        const int left_min = focus_viewport ?
                                 0 :
                                 gather_dock_panels(result . left_dock, docks, DockSide::Left, docks . left_dock_tab);
        const int right_min = focus_viewport ?
                                  0 :
                                  gather_dock_panels(result . right_dock, docks, DockSide::Right, docks . right_dock_tab);
        const int min_view    = std::clamp(available / 2, 200, Layout::minimum_viewport_width);
        const int spare       = std::max(0, available - left_min - right_min - min_view);
        const int left_extra  = left_min ? std::max(0, preferences . left_dock_width + Layout::gap - left_min) : 0;
        const int right_extra = right_min ? std::max(0, preferences . right_dock_width + Layout::gap - right_min) : 0;
        const int extra       = left_extra + right_extra;
        const int used        = std::min(extra, spare);
        const int left_share  = extra > 0 ? used * left_extra / extra : 0;
        const int dock_limit  = std::max(0, available - min_view);
        const int left_width  = std::min(dock_limit, left_min + left_share);
        const int right_width = std::min(dock_limit - left_width, right_min + used - left_share);

        const int  top            = Layout::dock_top;
        const int  bottom         = static_cast <int>(client . bottom) - Layout::status_height - Layout::gap;
        const int  left           = Layout::gap;
        const int  right          = static_cast <int>(client . right) - Layout::gap;
        int        viewport_left  = left;
        int        viewport_right = right;
        const auto dock           = [&](int width, bool on_right, DockColumn & column)
            {
            if (width == 0)
                {
                return;
                }
            auto & pane = result .* dock_panel(column . active) . region;
            if (on_right)
                {
                viewport_right    -= width;
                pane              = {viewport_right + Layout::gap, top, right, bottom};
                column . splitter = {viewport_right, top, pane . left, bottom};
                }
            else
                {
                viewport_left     += width;
                pane              = {left, top, viewport_left - Layout::gap, bottom};
                column . splitter = {pane . right, top, viewport_left, bottom};
                }
            if (column . count > 1U)
                {
                column . tabs = {pane . left, pane . top, pane . right, pane . top + Layout::dock_tabs_height};
                pane . top    = column . tabs . bottom;
                }
            };
        dock(left_width, false, result . left_dock);
        dock(right_width, true, result . right_dock);

        int        view_end       = bottom;
        const bool content_drawer = preferences . assets_visible && preferences . content_dock == DockSide::Bottom;
        if (!focus_viewport && (content_drawer || preferences . output_log_visible || diagnostics))
            {
            const bool log     = preferences . output_log_visible;
            const int  minimum = log || diagnostics ? Layout::minimum_output_log : Layout::minimum_assets;
            const int  maximum = std::max(
                                         minimum,
                                         bottom - top - 2 * Layout::viewport_inset -
                                         Layout::minimum_viewport_height - Layout::gap - Layout::drawer_tab_height
                                        );
            const int height = std::clamp(
                                          log || diagnostics ? preferences . output_log_height : preferences . assets_height,
                                          minimum,
                                          maximum
                                         );
            auto &     drawer         = log ? result . output_log : diagnostics ? result . diagnostics : result . assets;
            const bool under_outliner = !IsRectEmpty(&result . outliner) && result . outliner . right < viewport_left;
            drawer                    = {under_outliner ? left : viewport_left, bottom - height, viewport_right, bottom};
            result . drawer_tabs      = {drawer . left, drawer . top - Layout::drawer_tab_height, viewport_right, drawer . top};
            view_end                  = result . drawer_tabs . top - Layout::gap;
            result . drawer_splitter  = {drawer . left, view_end, viewport_right, result . drawer_tabs . top};
            if (under_outliner)
                {
                result . outliner . bottom             = view_end;
                result . left_dock . splitter . bottom = view_end;
                }
            }
        else if (!focus_viewport)
            {
            result . drawer_tabs = {viewport_left, bottom - Layout::drawer_tab_height, viewport_right, bottom};
            view_end             = result . drawer_tabs . top - Layout::gap;
            }
        result . viewport_frame = {viewport_left, top, viewport_right, view_end};
        result . viewport       = {
                viewport_left + Layout::viewport_inset,
                top + Layout::viewport_inset,
                viewport_right - Layout::viewport_inset,
                view_end - Layout::viewport_inset
                };
        return result;
        }
    } // namespace tajs::editor
