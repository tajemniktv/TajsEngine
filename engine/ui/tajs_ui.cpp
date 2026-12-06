#include "engine/ui/tajs_ui.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <ranges>
#include <utility>

namespace tajs::ui
    {
    namespace
        {
        constexpr float         infinity = std::numeric_limits <float>::infinity();
        constexpr Rect          unbounded{-1.0e9f, -1.0e9f, 2.0e9f, 2.0e9f};
        constexpr std::uint32_t tab_key     = 0x09;
        constexpr std::uint32_t escape_key  = 0x1b;
        constexpr float         scroll_step = 42;

        bool finite_rect(Rect bounds)
            {
            return std::isfinite(bounds . x) && std::isfinite(bounds . y) &&
                   std::isfinite(bounds . right()) && std::isfinite(bounds . bottom());
            }

        float extent(Size size, Axis axis)
            {
            return axis == Axis::Horizontal ? size . width : size . height;
            }

        float extent(Rect bounds, Axis axis)
            {
            return extent(Size{bounds . width, bounds . height}, axis);
            }

        float start(Rect bounds, Axis axis)
            {
            return axis == Axis::Horizontal ? bounds . x : bounds . y;
            }

        float coordinate(Point point, Axis axis)
            {
            return axis == Axis::Horizontal ? point . x : point . y;
            }

        float layout_gap(const Widget & widget)
            {
            return std::max(widget . gap, widget . layout == Layout::Splitter ? 4.0f : 0.0f);
            }

        Rect segment(Rect bounds, Axis axis, float offset, float length)
            {
            if (axis == Axis::Horizontal)
                {
                bounds . x     += offset;
                bounds . width = length;
                }
            else
                {
                bounds . y      += offset;
                bounds . height = length;
                }
            return bounds;
            }

        Rect inset(Rect bounds, Insets padding)
            {
            return {
                    bounds . x + padding . left,
                    bounds . y + padding . top,
                    std::max(0.0f, bounds . width - padding . left - padding . right),
                    std::max(0.0f, bounds . height - padding . top - padding . bottom)
                    };
            }

        bool clips_children(const Widget & widget)
            {
            return widget . clip_children || widget . layout == Layout::ScrollView;
            }

        bool owns_pointer(const Widget & widget)
            {
            return widget . block_input || widget . focusable || widget . on_input ||
                   widget . layout == Layout::ScrollView || widget . layout == Layout::Splitter;
            }

        std::vector <Widget *> active_children(Widget & widget)
            {
            std::vector <Widget *> children;
            children . reserve(widget . children . size());
            for (auto & child : widget . children)
                {
                if (child -> visible)
                    {
                    children . push_back(child . get());
                    }
                }
            return children;
            }

        Size measure(Widget & widget, Size available)
            {
            const auto inner = inset({0.0F, 0.0F, available . width, available . height}, widget . padding);
            Size       limit{inner . width, inner . height};
            if (widget . layout == Layout::ScrollView)
                {
                if (widget . orientation == Axis::Horizontal)
                    {
                    limit . width = infinity;
                    }
                else
                    {
                    limit . height = infinity;
                    }
                }
            const auto  children     = active_children(widget);
            const bool  row          = widget . layout == Layout::Row;
            const bool  column       = widget . layout == Layout::Column;
            const bool  linear       = row || column || widget . layout == Layout::Splitter || widget . layout == Layout::ScrollView;
            const Axis  axis         = row ? Axis::Horizontal : column ? Axis::Vertical : widget . orientation;
            const auto  grid_columns = std::max <std::size_t>(1, widget . columns);
            const float gap          = layout_gap(widget);
            Size        content{};
            Size        cell{};
            Size        docked{};
            Size        fill{};
            bool        has_fill = false;
            for (auto * child : children)
                {
                const Size desired = measure(*child, limit);
                if (linear)
                    {
                    if (axis == Axis::Horizontal)
                        {
                        content . width  += desired . width;
                        content . height = std::max(content . height, desired . height);
                        }
                    else
                        {
                        content . width  = std::max(content . width, desired . width);
                        content . height += desired . height;
                        }
                    }
                else if (widget . layout == Layout::Absolute)
                    {
                    content . width  = std::max(content . width, child -> placement . x + desired . width);
                    content . height = std::max(content . height, child -> placement . y + desired . height);
                    }
                else if (widget . layout == Layout::Grid)
                    {
                    cell . width  = std::max(cell . width, desired . width);
                    cell . height = std::max(cell . height, desired . height);
                    }
                else if (widget . layout == Layout::DockPanel)
                    {
                    switch (child -> dock)
                        {
                        case Dock::Left:
                        case Dock::Right:
                            content . width = std::max(content . width, docked . width + desired . width);
                            content . height = std::max(content . height, docked . height + desired . height);
                            docked . width   += desired . width + gap;
                            break;
                        case Dock::Top:
                        case Dock::Bottom:
                            content . width = std::max(content . width, docked . width + desired . width);
                            content . height = std::max(content . height, docked . height + desired . height);
                            docked . height  += desired . height + gap;
                            break;
                        case Dock::Fill:
                            fill . width = std::max(fill . width, desired . width);
                            fill . height = std::max(fill . height, desired . height);
                            has_fill      = true;
                            break;
                        }
                    }
                else
                    {
                    content . width  = std::max(content . width, desired . width);
                    content . height = std::max(content . height, desired . height);
                    }
                }
            if (linear && children . size() > 1ULL)
                {
                const float gaps                                                = gap * static_cast <float>(children . size() - 1ULL);
                (axis == Axis::Horizontal ? content . width : content . height) += gaps;
                }
            else if (widget . layout == Layout::Grid && !children . empty())
                {
                const auto rows  = (children . size() - 1ULL) / grid_columns + 1ULL;
                content . width  = std::max(content . width, (cell . width + gap) * static_cast <float>(grid_columns) - gap);
                content . height = std::max(content . height, (cell . height + gap) * static_cast <float>(rows) - gap);
                }
            else if (widget . layout == Layout::DockPanel && has_fill)
                {
                content . width  = std::max(content . width, docked . width + fill . width);
                content . height = std::max(content . height, docked . height + fill . height);
                }
            if (widget . on_measure)
                {
                const auto intrinsic = widget . on_measure(widget, limit);
                content . width      = std::max(content . width, intrinsic . width);
                content . height     = std::max(content . height, intrinsic . height);
                }
            const auto desired_extent = [](
                    float proposed,
                    float preferred,
                    float placed,
                    float minimum,
                    float maximum,
                    float available_extent
                    )
                {
                const float target = placed > 0.0F ? placed : preferred > 0.0F ? preferred : proposed;
                return std::clamp(target, minimum, std::max(minimum, std::min(available_extent, maximum)));
                };
            widget . desired_size = {
                    desired_extent(
                                   content . width + widget . padding . left + widget . padding . right,
                                   widget . preferred_size . width,
                                   widget . placement . width,
                                   widget . min_size . width,
                                   widget . max_size . width,
                                   available . width
                                  ),
                    desired_extent(
                                   content . height + widget . padding . top + widget . padding . bottom,
                                   widget . preferred_size . height,
                                   widget . placement . height,
                                   widget . min_size . height,
                                   widget . max_size . height,
                                   available . height
                                  )
                    };
            return widget . desired_size;
            }

        void arrange_widget(Widget & widget, Rect bounds);

        void arrange_linear(Widget & widget, Rect bounds, const std::vector <Widget *> & children, Axis axis)
            {
            struct Track
                {
                float length;
                float minimum;
                float maximum;
                float weight;
                };
            if (children . empty())
                {
                return;
                }
            std::vector <Track> tracks;
            tracks . reserve(children . size());
            const float gap        = layout_gap(widget);
            float       spare      = extent(bounds, axis) - gap * static_cast <float>(children . size() - 1ULL);
            float       shrinkable = 0.0F;
            for (const auto * child : children)
                {
                const float length  = extent(child -> desired_size, axis);
                const float minimum = extent(child -> min_size, axis);
                tracks . push_back({length, minimum, extent(child -> max_size, axis), std::max(child -> weight, 0.0f)});
                spare      -= length;
                shrinkable += length - minimum;
                }
            if (spare < 0.0F && shrinkable > 0.0F)
                {
                const float amount = std::min(1.0f, -spare / shrinkable);
                for (auto & track : tracks)
                    {
                    track . length -= (track . length - track . minimum) * amount;
                    }
                }
            while (spare > 0.01f)
                {
                float total_weight = 0.0F;
                for (const auto & track : tracks)
                    {
                    if (track . length < track . maximum)
                        {
                        total_weight += track . weight;
                        }
                    }
                if (total_weight <= 0.0F)
                    {
                    break;
                    }
                const float share    = spare / total_weight;
                float       consumed = 0.0F;
                for (auto & track : tracks)
                    {
                    const float extra = std::clamp(track . maximum - track . length, 0.0f, track . weight * share);
                    consumed          += extra;
                    track . length    += extra;
                    }
                if (consumed <= 0.01f)
                    {
                    break;
                    }
                spare -= consumed;
                }
            float offset = 0.0F;
            for (std::size_t i = 0ULL; i < children . size(); ++i)
                {
                arrange_widget(*children[i], segment(bounds, axis, offset, tracks[i] . length));
                offset += tracks[i] . length + gap;
                }
            }

        void arrange_docked(Widget & widget, Rect bounds, const std::vector <Widget *> & children)
            {
            const float gap = layout_gap(widget);
            for (auto * child : children)
                {
                if (child -> dock == Dock::Fill)
                    {
                    continue;
                    }
                const Axis  axis      = child -> dock == Dock::Left || child -> dock == Dock::Right ? Axis::Horizontal : Axis::Vertical;
                const float available = extent(bounds, axis);
                const float used      = std::min(available, extent(child -> desired_size, axis));
                const float occupied  = std::min(available, used + gap);
                const bool  leading   = child -> dock == Dock::Left || child -> dock == Dock::Top;
                arrange_widget(*child, segment(bounds, axis, leading ? 0.0F : available - used, used));
                bounds = segment(bounds, axis, leading ? occupied : 0.0F, available - occupied);
                }
            for (auto * child : children)
                {
                if (child -> dock == Dock::Fill)
                    {
                    arrange_widget(*child, bounds);
                    }
                }
            }

        float split_position(const Widget & widget, Rect bounds, const Widget & first, const Widget & second)
            {
            const auto  axis       = widget . orientation;
            const float width      = std::max(0.0f, extent(bounds, axis) - layout_gap(widget));
            const float min_first  = std::min(width, extent(first . min_size, axis));
            const float min_second = std::min(width - min_first, extent(second . min_size, axis));
            return std::clamp(widget . splitter_fraction * width, min_first, width - min_second);
            }

        void arrange_widget(Widget & widget, Rect bounds)
            {
            widget . bounds      = bounds;
            bounds               = inset(bounds, widget . padding);
            const auto  children = active_children(widget);
            const float gap      = layout_gap(widget);
            switch (widget . layout)
                {
                case Layout::Absolute:
                    for (auto * child : children)
                        {
                        auto placed     = child -> placement;
                        placed . x      += bounds . x;
                        placed . y      += bounds . y;
                        placed . width  = placed . width > 0.0F ? placed . width : child -> desired_size . width;
                        placed . height = placed . height > 0.0F ? placed . height : child -> desired_size . height;
                        arrange_widget(*child, placed);
                        }
                    break;
                case Layout::Row:
                case Layout::Column:
                    arrange_linear(widget, bounds, children, widget . layout == Layout::Row ? Axis::Horizontal : Axis::Vertical);
                    break;
                case Layout::Overlay:
                    for (auto * child : children)
                        {
                        arrange_widget(*child, bounds);
                        }
                    break;
                case Layout::Grid:
                    {
                    if (children . empty())
                        {
                        break;
                        }
                    const auto  columns = std::max <std::size_t>(1, widget . columns);
                    const auto  rows    = (children . size() - 1ULL) / columns + 1ULL;
                    const float width   = std::max(0.0f, (bounds . width + gap) / static_cast <float>(columns) - gap);
                    const float height  = std::max(0.0f, (bounds . height + gap) / static_cast <float>(rows) - gap);
                    for (std::size_t i = 0ULL; i < children . size(); ++i)
                        {
                        arrange_widget(
                                       *children[i],
                                       {
                                       bounds . x + static_cast <float>(i % columns) * (width + gap),
                                       bounds . y + static_cast <float>(i / columns) * (height + gap),
                                       width,
                                       height
                                       }
                                      );
                        }
                    break;
                    }
                case Layout::ScrollView:
                    {
                    const auto axis         = widget . orientation;
                    widget . content_extent = 0.0F;
                    for (const auto * child : children)
                        {
                        widget . content_extent += extent(child -> desired_size, axis);
                        }
                    if (children . size() > 1ULL)
                        {
                        widget . content_extent += gap * static_cast <float>(children . size() - 1ULL);
                        }
                    widget . scroll_offset = std::clamp(
                                                        widget . scroll_offset,
                                                        0.0f,
                                                        std::max(0.0f, widget . content_extent - extent(bounds, axis))
                                                       );
                    float offset = -widget . scroll_offset;
                    for (auto * child : children)
                        {
                        const float length = extent(child -> desired_size, axis);
                        arrange_widget(*child, segment(bounds, axis, offset, length));
                        offset += length + gap;
                        }
                    break;
                    }
                case Layout::Splitter:
                    {
                    const auto axis = widget . orientation;
                    if (children . size() != 2ULL)
                        {
                        arrange_linear(widget, bounds, children, axis);
                        break;
                        }
                    const float position = split_position(widget, bounds, *children[0ULL], *children[1ULL]);
                    const float trailing = std::min(extent(bounds, axis), position + gap);
                    arrange_widget(*children[0ULL], segment(bounds, axis, 0.0F, position));
                    arrange_widget(*children[1ULL], segment(bounds, axis, trailing, extent(bounds, axis) - trailing));
                    break;
                    }
                case Layout::DockPanel:
                    arrange_docked(widget, bounds, children);
                    break;
                }
            }

        void draw_widget(const Widget & widget, DrawList & list)
            {
            if (!widget . visible)
                {
                return;
                }
            if (widget . on_paint)
                {
                widget . on_paint(widget, list);
                }
            const bool clip = clips_children(widget);
            if (clip)
                {
                list . push_clip(inset(widget . bounds, widget . padding));
                }
            for (const auto & child : widget . children)
                {
                draw_widget(*child, list);
                }
            if (clip)
                {
                list . pop_clip();
                }
            }

        template <class Node> Node * find_widget(Node & widget, std::string_view id)
            {
            if (widget . id == id)
                {
                return &widget;
                }
            for (auto & child : widget . children)
                {
                if (auto * found = find_widget <Node>(*child, id))
                    {
                    return found;
                    }
                }
            return nullptr;
            }

        using Route = std::vector <Widget *>;

        bool find_route(Widget & widget, std::string_view id, Route & route)
            {
            if (id . empty() || !widget . visible || !widget . enabled)
                {
                return false;
                }
            route . push_back(&widget);
            if (widget . id == id)
                {
                return true;
                }
            for (auto & child : widget . children)
                {
                if (find_route(*child, id, route))
                    {
                    return true;
                    }
                }
            route . pop_back();
            return false;
            }

        bool hit_route(Widget & widget, Point point, Rect clip, Route & route)
            {
            if (!widget . visible || !widget . enabled || !clip . contains(point))
                {
                return false;
                }
            route . push_back(&widget);
            const auto child_clip = clips_children(widget) ? intersect(clip, inset(widget . bounds, widget . padding)) : clip;
            for (auto & child : widget . children | std::views::reverse)
                {
                if (hit_route(*child, point, child_clip, route))
                    {
                    return true;
                    }
                }
            if (widget . bounds . contains(point) && owns_pointer(widget))
                {
                return true;
                }
            route . pop_back();
            return false;
            }

        void focusable_widgets(Widget & widget, Route & widgets)
            {
            if (!widget . visible || !widget . enabled)
                {
                return;
                }
            if (widget . focusable && !widget . id . empty())
                {
                widgets . push_back(&widget);
                }
            for (auto & child : widget . children)
                {
                focusable_widgets(*child, widgets);
                }
            }

        void inspect_widget(
                const Widget &               widget,
                std::string_view             parent,
                Rect                         clip,
                bool                         enabled,
                std::vector <SemanticNode> & output
                )
            {
            if (!widget . visible)
                {
                return;
                }
            enabled = enabled && widget . enabled;
            if (!widget . id . empty())
                {
                auto actions = widget . actions;
                if (widget . focusable && std::ranges::find(actions, Action::Focus) == actions . end())
                    {
                    actions . push_back(Action::Focus);
                    }
                output . push_back(
                                   {
                                   widget . id,
                                   std::string(parent),
                                   widget . role,
                                   widget . label,
                                   widget . value,
                                   intersect(widget . bounds, clip),
                                   enabled,
                                   widget . focused,
                                   std::move(actions)
                                   }
                                  );
                parent = widget . id;
                }
            const auto child_clip = clips_children(widget) ? intersect(clip, inset(widget . bounds, widget . padding)) : clip;
            for (const auto & child : widget . children)
                {
                inspect_widget(*child, parent, child_clip, enabled, output);
                }
            }

        InputReply send(Widget * widget, const InputEvent & event)
            {
            return widget && widget -> on_input ? widget -> on_input(*widget, event) : InputReply::Ignored;
            }

        bool reveal(Widget & widget, Rect target)
            {
            const auto  axis       = widget . orientation;
            const auto  area       = inset(widget . bounds, widget . padding);
            const auto  top        = start(area, axis);
            const auto  size       = extent(area, axis);
            const auto  position   = start(target, axis);
            const auto  end        = position + extent(target, axis);
            const auto  offset     = widget . scroll_offset;
            const float difference = position < top || extent(target, axis) >= size ?
                                         position - top :
                                         std::max(0.0f, end - top - size);
            widget . scroll_offset = std::clamp(offset + difference, 0.0f, std::max(0.0f, widget . content_extent - size));
            return offset != widget . scroll_offset;
            }
        } // namespace

    bool Rect::contains(Point point) const
        {
        return point . x >= x && point . x < right() && point . y >= y && point . y < bottom();
        }

    Rect intersect(Rect first, Rect second)
        {
        const float x = std::max(first . x, second . x);
        const float y = std::max(first . y, second . y);
        return {
                x,
                y,
                std::max(0.0f, std::min(first . right(), second . right()) - x),
                std::max(0.0f, std::min(first . bottom(), second . bottom()) - y)
                };
        }

    void DrawList::clear()
        {
        commands_ . clear();
        clips_ . clear();
        }

    Rect DrawList::clip() const
        {
        return clips_ . empty() ? unbounded : clips_ . back();
        }

    void DrawList::push_clip(Rect bounds)
        {
        clips_ . push_back(finite_rect(bounds) ? intersect(clip(), bounds) : Rect{});
        }

    void DrawList::pop_clip()
        {
        if (!clips_ . empty())
            {
            clips_ . pop_back();
            }
        }

    bool DrawList::visible(Rect bounds, Color color) const
        {
        return color . a > 0 && finite_rect(bounds) && !intersect(bounds, clip()) . empty();
        }

    void DrawList::rectangle(Rect bounds, Color color, float radius, Color stroke)
        {
        if (visible(bounds, color) || visible(bounds, stroke))
            {
            const auto maximum = std::min(bounds . width, bounds . height) * .5f;
            commands_ . push_back(
                                  {
                                  .type   = DrawType::Rectangle,
                                  .bounds = bounds,
                                  .clip   = clip(),
                                  .color  = color,
                                  .radius = std::isnan(radius) ? 0.0f : std::clamp(radius, 0.0f, maximum),
                                  .stroke = stroke
                                  }
                                 );
            }
        }

    void DrawList::image(Rect bounds, TextureId texture, Rect uv, Color color, float radius)
        {
        if (texture && finite_rect(uv) && visible(bounds, color))
            {
            const auto maximum = std::min(bounds . width, bounds . height) * .5f;
            commands_ . push_back(
                                  {
                                  .type    = DrawType::Image,
                                  .bounds  = bounds,
                                  .clip    = clip(),
                                  .color   = color,
                                  .texture = texture,
                                  .uv      = uv,
                                  .radius  = std::isnan(radius) ? 0.0f : std::clamp(radius, 0.0f, maximum)
                                  }
                                 );
            }
        }

    void DrawList::text(Rect bounds, std::wstring_view text, float size, Color color, bool semibold, Font font)
        {
        if (!text . empty() && std::isfinite(size) && size > 0 && visible(bounds, color))
            {
            commands_ . push_back(
                                  {
                                  .type      = DrawType::Text,
                                  .bounds    = bounds,
                                  .clip      = clip(),
                                  .color     = color,
                                  .text      = std::wstring(text),
                                  .font_size = size,
                                  .semibold  = semibold,
                                  .font      = font
                                  }
                                 );
            }
        }

    Widget & Widget::add(Widget child)
        {
        return *children . emplace_back(std::make_unique <Widget>(std::move(child)));
        }

    Tree::Tree()
        {
        root_ . role = Role::Window;
        }

    void Tree::replace(Widget root)
        {
        Route route;
        if (!capture_id_ . empty() && !find_route(root, capture_id_, route))
            {
            cancel();
            }
        route . clear();
        if (!focus_id_ . empty() && (!find_route(root, focus_id_, route) || !route . back() -> focusable))
            {
            focus({});
            }
        route . clear();
        if (!hover_id_ . empty() && !find_route(root, hover_id_, route))
            {
            set_hover(nullptr, pointer_);
            }
        root_ = std::move(root);
        if (auto * widget = captured())
            {
            widget -> captured = true;
            }
        if (auto * widget = focused())
            {
            widget -> focused = true;
            }
        if (auto * widget = hovered())
            {
            widget -> hovered = true;
            }
        invalidate(Dirty::Layout);
        }

    Widget * Tree::find(std::string_view id)
        {
        return id . empty() ? nullptr : find_widget(root_, id);
        }

    const Widget * Tree::find(std::string_view id) const
        {
        return id . empty() ? nullptr : find_widget(root_, id);
        }

    void Tree::invalidate(Dirty flags)
        {
        dirty_ = dirty_ | flags;
        if (has(flags, Dirty::Layout) || has(flags, Dirty::Paint))
            {
            dirty_ = dirty_ | Dirty::Paint | Dirty::Present;
            }
        }

    void Tree::clear_dirty(Dirty flags)
        {
        dirty_ = static_cast <Dirty>(static_cast <std::uint8_t>(dirty_) & ~static_cast <std::uint8_t>(flags));
        }

    void Tree::arrange(Rect viewport)
        {
        measure(root_, {viewport . width, viewport . height});
        arrange_widget(root_, viewport);
        clear_dirty(Dirty::Layout);
        invalidate(Dirty::Paint);
        }

    void Tree::draw(DrawList & list) const
        {
        list . push_clip(root_ . bounds);
        draw_widget(root_, list);
        list . pop_clip();
        }

    void Tree::set_hover(Widget * widget, Point position)
        {
        const std::string_view next = widget ? widget -> id : std::string_view{};
        if (next == hover_id_)
            {
            return;
            }
        if (auto * old = hovered())
            {
            old -> hovered = false;
            send(old, {.type = InputType::PointerLeave, .position = position});
            }
        hover_id_ = next;
        if (!hover_id_ . empty())
            {
            widget -> hovered = true;
            send(widget, {.type = InputType::PointerEnter, .position = position});
            }
        invalidate(Dirty::Paint);
        }

    void Tree::set_capture(Widget * widget)
        {
        if (auto * old = captured())
            {
            old -> captured = false;
            }
        capture_id_ = widget ? widget -> id : std::string{};
        if (!capture_id_ . empty())
            {
            widget -> captured = true;
            }
        else
            {
            splitter_origin_ . reset();
            capture_button_ = PointerButton::None;
            }
        invalidate(Dirty::Paint);
        }

    bool Tree::focus(std::string_view id)
        {
        if (id == focus_id_)
            {
            return !id . empty();
            }
        Route route;
        if (!id . empty() && (!find_route(root_, id, route) || !route . back() -> focusable))
            {
            return false;
            }
        if (auto * old = focused())
            {
            old -> focused = false;
            send(old, {.type = InputType::FocusLost});
            }
        focus_id_ = id;
        if (!route . empty())
            {
            route . back() -> focused = true;
            reveal_target(route);
            send(route . back(), {.type = InputType::FocusGained});
            }
        invalidate(Dirty::Paint);
        return true;
        }

    bool Tree::move_focus(bool reverse)
        {
        Route widgets;
        focusable_widgets(root_, widgets);
        if (widgets . empty())
            {
            return false;
            }
        const auto current = std::ranges::find(widgets, focused());
        const auto index   = static_cast <std::size_t>(current - widgets . begin());
        const auto next    = reverse ? (index == 0ULL ? widgets . size() - 1ULL : index - 1ULL) : (index + 1ULL) % widgets . size();
        return focus(widgets[current == widgets . end() && !reverse ? 0ULL : next] -> id);
        }

    void Tree::reveal_target(const Route & route)
        {
        for (auto it = std::next(route . rbegin()); it != route . rend(); ++it)
            {
            if ((*it) -> layout == Layout::ScrollView && reveal(**it, route . back() -> bounds))
                {
                arrange(root_ . bounds);
                }
            }
        }

    void Tree::cancel()
        {
        if (auto * widget = captured())
            {
            if (splitter_origin_)
                {
                widget -> splitter_fraction = *splitter_origin_;
                invalidate(Dirty::Layout);
                }
            send(widget, {.type = InputType::PointerCancel, .position = pointer_, .button = capture_button_});
            set_capture(nullptr);
            }
        capture_button_ = PointerButton::None;
        }

    bool Tree::dispatch_route(const Route & route, const InputEvent & event)
        {
        for (auto * widget : route | std::views::reverse)
            {
            switch (send(widget, event))
                {
                case InputReply::Capture:
                    if (event . type == InputType::PointerDown && !widget -> id . empty() && !captured())
                        {
                        set_capture(widget);
                        capture_button_ = event . button;
                        }
                    invalidate(Dirty::Paint);
                    return true;
                case InputReply::Release:
                    if (widget == captured())
                        {
                        set_capture(nullptr);
                        }
                    invalidate(Dirty::Paint);
                    return true;
                case InputReply::Handled:
                    invalidate(Dirty::Paint);
                    return true;
                case InputReply::Ignored:
                    break;
                }
            const auto axis   = widget -> orientation;
            const auto bounds = inset(widget -> bounds, widget -> padding);
            if (widget -> layout == Layout::ScrollView && event . type == InputType::Wheel)
                {
                const auto offset       = widget -> scroll_offset;
                const auto limit        = std::max(0.0f, widget -> content_extent - extent(bounds, axis));
                widget -> scroll_offset = std::clamp(offset - event . wheel * scroll_step, 0.0f, limit);
                if (widget -> scroll_offset != offset)
                    {
                    invalidate(Dirty::Layout);
                    return true;
                    }
                }
            if (widget -> layout == Layout::Splitter && !widget -> id . empty())
                {
                const auto children = active_children(*widget);
                if (children . size() == 2ULL)
                    {
                    const float gap      = layout_gap(*widget);
                    const float position = split_position(*widget, bounds, *children[0ULL], *children[1ULL]);
                    const float offset   = coordinate(event . position, axis) - start(bounds, axis);
                    if (event . type == InputType::PointerDown && event . button == PointerButton::Left && !captured() &&
                        offset >= position && offset < position + gap)
                        {
                        set_capture(widget);
                        capture_button_  = event . button;
                        splitter_origin_ = widget -> splitter_fraction;
                        return true;
                        }
                    const float available = extent(bounds, axis) - gap;
                    if (event . type == InputType::PointerMove && widget == captured() && available > 0.0F)
                        {
                        widget -> splitter_fraction = std::clamp((offset - gap / 2.0F) / available, 0.0f, 1.0f);
                        invalidate(Dirty::Layout);
                        return true;
                        }
                    }
                }
            if (widget -> block_input && (event . type == InputType::PointerMove || event . type == InputType::PointerDown ||
                                          event . type == InputType::PointerUp || event . type == InputType::Wheel))
                {
                return true;
                }
            }
        return false;
        }

    bool Tree::dispatch(const InputEvent & event)
        {
        Route route;
        switch (event . type)
            {
            case InputType::FocusLost:
                cancel();
                focus({});
                return false;
            case InputType::PointerCancel:
                {
                const bool was_captured = captured() != nullptr;
                cancel();
                return was_captured;
                }
            case InputType::PointerLeave:
                set_hover(nullptr, event . position);
                return false;
            case InputType::KeyDown:
            case InputType::KeyUp:
            case InputType::Text:
            case InputType::CompositionUpdate:
            case InputType::CompositionCommit:
            case InputType::CompositionEnd:
                if (event . type == InputType::KeyDown && event . key == escape_key && captured())
                    {
                    cancel();
                    return true;
                    }
                find_route(root_, focus_id_, route);
                if (dispatch_route(route, event))
                    {
                    return true;
                    }
                return event . type == InputType::KeyDown && event . key == tab_key && !event . alt &&
                       !event . control && move_focus(event . shift);
            case InputType::PointerMove:
            case InputType::PointerDown:
            case InputType::PointerUp:
            case InputType::Wheel:
                break;
            default:
                return false;
            }

        pointer_ = event . position;
        hit_route(root_, event . position, root_ . bounds, route);
        if (event . type != InputType::Wheel)
            {
            set_hover(route . empty() ? nullptr : route . back(), event . position);
            }
        if (event . type == InputType::PointerDown && !captured())
            {
            const auto focusable = std::find_if(
                                                route . rbegin(),
                                                route . rend(),
                                                [](const Widget * widget)
                                                    {
                                                    return widget -> focusable && !widget -> id . empty();
                                                    }
                                               );
            focus(focusable == route . rend() ? std::string_view{} : (*focusable) -> id);
            }
        if (captured() && event . type != InputType::Wheel)
            {
            route . clear();
            find_route(root_, capture_id_, route);
            }
        const bool was_captured = captured() != nullptr;
        const bool handled      = dispatch_route(route, event);
        if (event . type == InputType::PointerUp && was_captured &&
            (capture_button_ == PointerButton::None || event . button == capture_button_))
            {
            if (captured())
                {
                set_capture(nullptr);
                }
            return true;
            }
        return handled;
        }

    std::vector <SemanticNode> Tree::semantics() const
        {
        std::vector <SemanticNode> nodes;
        inspect_widget(root_, {}, root_ . bounds, true, nodes);
        return nodes;
        }

    void bind_button(Widget & widget, std::function <void()> activate)
        {
        widget . focusable = true;
        widget . actions   = {Action::Activate, Action::Focus};
        widget . on_input  = [activate](Widget & self, const InputEvent & event)
            {
            if (event . type == InputType::PointerDown && event . button == PointerButton::Left)
                return InputReply::Capture;
            if (event . type == InputType::PointerUp && event . button == PointerButton::Left && self . captured)
                {
                if (self . bounds . contains(event . position))
                    activate();
                return InputReply::Release;
                }
            if (event . type == InputType::KeyDown && (event . key == 13U || event . key == 32U))
                {
                activate();
                return InputReply::Handled;
                }
            return InputReply::Ignored;
            };
        widget . on_action = [activate = std::move(activate)](Widget &, Action action, std::wstring_view)
            {
            if (action != Action::Activate)
                return false;
            activate();
            return true;
            };
        }

    bool Tree::perform(std::string_view id, Action action, std::wstring_view value)
        {
        Route route;
        if (!find_route(root_, id, route))
            {
            return false;
            }
        auto * widget = route . back();
        if (std::ranges::any_of(route, [](const Widget * item) { return !item -> enabled || !item -> visible; }))
            {
            return false;
            }
        if (action == Action::Focus)
            {
            return focus(id);
            }
        if (std::ranges::find(widget -> actions, action) == widget -> actions . end())
            {
            return false;
            }
        if (widget -> on_action && widget -> on_action(*widget, action, value))
            {
            invalidate(Dirty::Paint);
            return true;
            }
        if (action == Action::ScrollIntoView)
            {
            reveal_target(route);
            return true;
            }
        return false;
        }

    IndexRange visible_items(std::size_t count, float item_extent, float offset, float viewport_extent, std::size_t overscan)
        {
        if (count == 0ULL || !std::isfinite(item_extent) || item_extent <= 0.0F ||
            !std::isfinite(offset) || !std::isfinite(viewport_extent) || viewport_extent <= 0.0F)
            {
            return {};
            }
        const auto index = [count](double row)
            {
            return row < static_cast <double>(count) ? static_cast <std::size_t>(row) : count;
            };
        const double start = std::max(0.0, static_cast <double>(offset));
        const auto   first = index(std::floor(start / item_extent));
        const auto   last  = index(std::ceil((start + viewport_extent) / item_extent));
        return {first - std::min(first, overscan), last + std::min(count - last, overscan)};
        }
    } // namespace tajs::ui
