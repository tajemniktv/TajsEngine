#include "engine/ui/tajs_ui.h"
#include "engine/ui/text_layout.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <mutex>
#include <ranges>
#include <utility>
#include <sstream>

namespace tajs::ui {
namespace {
constexpr float         infinity = std::numeric_limits<float>::infinity();
constexpr Rect          unbounded{.x = -1.0e9F, .y = -1.0e9F, .width = 2.0e9F, .height = 2.0e9F};
constexpr std::uint32_t tab_key = 0x09U;
constexpr std::uint32_t escape_key = 0x1b;
constexpr float         scroll_step = 42.0F;

bool finite_rect(Rect bounds) {
    return std::isfinite(bounds.x) && std::isfinite(bounds.y) && std::isfinite(bounds.right()) && std::isfinite(bounds.bottom());
}

float extent(Size size, Axis axis) { return axis == Axis::Horizontal ? size.width : size.height; }

float extent(Rect bounds, Axis axis) { return extent(Size{.width = bounds.width, .height = bounds.height}, axis); }

float start(Rect bounds, Axis axis) { return axis == Axis::Horizontal ? bounds.x : bounds.y; }

float coordinate(Point point, Axis axis) { return axis == Axis::Horizontal ? point.x : point.y; }

float layout_gap(Widget const& widget) { return std::max(widget.gap, widget.layout == Layout::Splitter ? 4.0F : 0.0F); }

Rect segment(Rect bounds, Axis axis, float const offset, float const length) {
    if (axis == Axis::Horizontal) {
        bounds.x += offset;
        bounds.width = length;
    } else {
        bounds.y += offset;
        bounds.height = length;
    }
    return bounds;
}

Rect inset(Rect bounds, Insets padding) {
    return {.x = bounds.x + padding.left,
            .y = bounds.y + padding.top,
            .width = std::max(0.0F, bounds.width - padding.left - padding.right),
            .height = std::max(0.0F, bounds.height - padding.top - padding.bottom)};
}

bool clips_children(Widget const& widget) { return widget.clip_children || widget.layout == Layout::ScrollView; }

bool owns_pointer(Widget const& widget) {
    return !widget.pointer_passthrough && (widget.block_input || widget.focusable || widget.on_input || widget.on_scroll ||
                                           widget.layout == Layout::ScrollView || widget.layout == Layout::Splitter);
}

std::vector<Widget*> active_children(Widget& widget) {
    std::vector<Widget*> children;
    children.reserve(widget.children.size());
    for (auto& child : widget.children) {
        if (child->visible) {
            children.push_back(child.get());
        }
    }
    return children;
}

Size measure(Widget& widget, Size available) {
    auto const inner = inset({.x = 0.0F, .y = 0.0F, .width = available.width, .height = available.height}, widget.padding);
    Size       limit{.width = inner.width, .height = inner.height};
    if (widget.layout == Layout::ScrollView) {
        if (widget.orientation == Axis::Horizontal) {
            limit.width = infinity;
        } else {
            limit.height = infinity;
        }
    }
    auto const  children = active_children(widget);
    bool const  row = widget.layout == Layout::Row;
    bool const  column = widget.layout == Layout::Column;
    bool const  linear = row || column || widget.layout == Layout::Splitter || widget.layout == Layout::ScrollView;
    Axis const  axis = row ? Axis::Horizontal : column ? Axis::Vertical : widget.orientation;
    auto const  grid_columns = std::max<std::size_t>(1, widget.columns);
    float const gap = layout_gap(widget);
    Size        content{};
    Size        cell{};
    Size        docked{};
    Size        fill{};
    bool        has_fill = false;
    for (auto* child : children) {
        Size const desired = measure(*child, limit);
        if (linear) {
            if (axis == Axis::Horizontal) {
                content.width += desired.width;
                content.height = std::max(content.height, desired.height);
            } else {
                content.width = std::max(content.width, desired.width);
                content.height += desired.height;
            }
        } else if (widget.layout == Layout::Absolute) {
            content.width = std::max(content.width, child->placement.x + desired.width);
            content.height = std::max(content.height, child->placement.y + desired.height);
        } else if (widget.layout == Layout::Grid) {
            cell.width = std::max(cell.width, desired.width);
            cell.height = std::max(cell.height, desired.height);
        } else if (widget.layout == Layout::DockPanel) {
            switch (child->dock) {
                case Dock::Left:
                case Dock::Right:
                    content.width = std::max(content.width, docked.width + desired.width);
                    content.height = std::max(content.height, docked.height + desired.height);
                    docked.width += desired.width + gap;
                    break;
                case Dock::Top:
                case Dock::Bottom:
                    content.width = std::max(content.width, docked.width + desired.width);
                    content.height = std::max(content.height, docked.height + desired.height);
                    docked.height += desired.height + gap;
                    break;
                case Dock::Fill:
                    fill.width = std::max(fill.width, desired.width);
                    fill.height = std::max(fill.height, desired.height);
                    has_fill = true;
                    break;
            }
        } else {
            content.width = std::max(content.width, desired.width);
            content.height = std::max(content.height, desired.height);
        }
    }
    if (linear && children.size() > 1ULL) {
        float const gaps = gap * static_cast<float>(children.size() - 1ULL);
        (axis == Axis::Horizontal ? content.width : content.height) += gaps;
    } else if (widget.layout == Layout::Grid && !children.empty()) {
        auto const rows = (children.size() - 1ULL) / grid_columns + 1ULL;
        content.width = std::max(content.width, (cell.width + gap) * static_cast<float>(grid_columns) - gap);
        content.height = std::max(content.height, (cell.height + gap) * static_cast<float>(rows) - gap);
    } else if (widget.layout == Layout::DockPanel && has_fill) {
        content.width = std::max(content.width, docked.width + fill.width);
        content.height = std::max(content.height, docked.height + fill.height);
    }
    if (widget.on_measure) {
        auto const intrinsic = widget.on_measure(widget, limit);
        content.width = std::max(content.width, intrinsic.width);
        content.height = std::max(content.height, intrinsic.height);
    }
    auto const desired_extent = [](float const proposed, float const preferred, float const placed, float const minimum,
                                   float const maximum, float const available_extent) {
        float const target = placed > 0.0F ? placed : preferred > 0.0F ? preferred : proposed;
        return std::clamp(target, minimum, std::max(minimum, std::min(available_extent, maximum)));
    };
    widget.desired_size = {.width = desired_extent(content.width + widget.padding.left + widget.padding.right, widget.preferred_size.width,
                                                   widget.placement.width, widget.min_size.width, widget.max_size.width, available.width),
                           .height =
                               desired_extent(content.height + widget.padding.top + widget.padding.bottom, widget.preferred_size.height,
                                              widget.placement.height, widget.min_size.height, widget.max_size.height, available.height)};
    return widget.desired_size;
}

void arrange_widget(Widget& widget, Rect bounds);

void arrange_linear(Widget const& widget, Rect bounds, std::vector<Widget*> const& children, Axis axis) {
    struct Track {
        float length;
        float minimum;
        float maximum;
        float weight;
    };
    if (children.empty()) {
        return;
    }
    std::vector<Track> tracks;
    tracks.reserve(children.size());
    float const gap = layout_gap(widget);
    float       spare = extent(bounds, axis) - gap * static_cast<float>(children.size() - 1ULL);
    float       shrinkable = 0.0F;
    for (auto const* child : children) {
        float const length = extent(child->desired_size, axis);
        float const minimum = extent(child->min_size, axis);
        tracks.push_back(
            {.length = length, .minimum = minimum, .maximum = extent(child->max_size, axis), .weight = std::max(child->weight, 0.0F)});
        spare -= length;
        shrinkable += length - minimum;
    }
    if (spare < 0.0F && shrinkable > 0.0F) {
        float const amount = std::min(1.0F, -spare / shrinkable);
        for (auto& track : tracks) {
            track.length -= (track.length - track.minimum) * amount;
        }
    }
    while (spare > 0.01F) {
        float total_weight = 0.0F;
        for (auto const& track : tracks) {
            if (track.length < track.maximum) {
                total_weight += track.weight;
            }
        }
        if (total_weight <= 0.0F) {
            break;
        }
        float const share = spare / total_weight;
        float       consumed = 0.0F;
        for (auto& track : tracks) {
            float const extra = std::clamp(track.maximum - track.length, 0.0F, track.weight * share);
            consumed += extra;
            track.length += extra;
        }
        if (consumed <= 0.01F) {
            break;
        }
        spare -= consumed;
    }
    float offset = 0.0F;
    for (std::size_t i = 0ULL; i < children.size(); ++i) {
        arrange_widget(*children[i], segment(bounds, axis, offset, tracks[i].length));
        offset += tracks[i].length + gap;
    }
}

void arrange_docked(Widget const& widget, Rect bounds, std::vector<Widget*> const& children) {
    float const gap = layout_gap(widget);
    for (auto* child : children) {
        if (child->dock == Dock::Fill) {
            continue;
        }
        Axis const  axis = child->dock == Dock::Left || child->dock == Dock::Right ? Axis::Horizontal : Axis::Vertical;
        float const available = extent(bounds, axis);
        float const used = std::min(available, extent(child->desired_size, axis));
        float const occupied = std::min(available, used + gap);
        bool const  leading = child->dock == Dock::Left || child->dock == Dock::Top;
        arrange_widget(*child, segment(bounds, axis, leading ? 0.0F : available - used, used));
        bounds = segment(bounds, axis, leading ? occupied : 0.0F, available - occupied);
    }
    for (auto* child : children) {
        if (child->dock == Dock::Fill) {
            arrange_widget(*child, bounds);
        }
    }
}

float split_position(Widget const& widget, Rect bounds, Widget const& first, Widget const& second) {
    auto const  axis = widget.orientation;
    float const width = std::max(0.0F, extent(bounds, axis) - layout_gap(widget));
    float const min_first = std::min(width, extent(first.min_size, axis));
    float const min_second = std::min(width - min_first, extent(second.min_size, axis));
    return std::clamp(widget.splitter_fraction * width, min_first, width - min_second);
}

void arrange_widget(Widget& widget, Rect bounds) {
    widget.bounds = bounds;
    bounds = inset(bounds, widget.padding);
    auto const  children = active_children(widget);
    float const gap = layout_gap(widget);
    switch (widget.layout) {
        case Layout::Absolute:
            for (auto* child : children) {
                auto placed = child->placement;
                placed.x += bounds.x;
                placed.y += bounds.y;
                placed.width = placed.width > 0.0F ? placed.width : child->desired_size.width;
                placed.height = placed.height > 0.0F ? placed.height : child->desired_size.height;
                arrange_widget(*child, placed);
            }
            break;
        case Layout::Row:
        case Layout::Column:
            arrange_linear(widget, bounds, children, widget.layout == Layout::Row ? Axis::Horizontal : Axis::Vertical);
            break;
        case Layout::Overlay:
            for (auto* child : children) {
                arrange_widget(*child, bounds);
            }
            break;
        case Layout::Grid: {
            if (children.empty()) {
                break;
            }
            auto const  columns = std::max<std::size_t>(1, widget.columns);
            auto const  rows = (children.size() - 1ULL) / columns + 1ULL;
            float const width = std::max(0.0F, (bounds.width + gap) / static_cast<float>(columns) - gap);
            float const height = std::max(0.0F, (bounds.height + gap) / static_cast<float>(rows) - gap);
            for (std::size_t i = 0ULL; i < children.size(); ++i) {
                auto const row = i / columns;
                auto const column = i % columns;
                arrange_widget(*children[i], {.x = bounds.x + static_cast<float>(column) * (width + gap),
                                              .y = bounds.y + static_cast<float>(row) * (height + gap),
                                              .width = width,
                                              .height = height});
            }
            break;
        }
        case Layout::ScrollView: {
            auto const axis = widget.orientation;
            widget.content_extent = 0.0F;
            for (auto const* child : children) {
                widget.content_extent += extent(child->desired_size, axis);
            }
            if (children.size() > 1ULL) {
                widget.content_extent += gap * static_cast<float>(children.size() - 1ULL);
            }
            widget.scroll_offset = std::clamp(widget.scroll_offset, 0.0F, std::max(0.0F, widget.content_extent - extent(bounds, axis)));
            float offset = -widget.scroll_offset;
            for (auto* child : children) {
                float const length = extent(child->desired_size, axis);
                arrange_widget(*child, segment(bounds, axis, offset, length));
                offset += length + gap;
            }
            break;
        }
        case Layout::Splitter: {
            auto const axis = widget.orientation;
            if (children.size() != 2ULL) {
                arrange_linear(widget, bounds, children, axis);
                break;
            }
            float const position = split_position(widget, bounds, *children[0ULL], *children[1ULL]);
            float const trailing = std::min(extent(bounds, axis), position + gap);
            arrange_widget(*children[0ULL], segment(bounds, axis, 0.0F, position));
            arrange_widget(*children[1ULL], segment(bounds, axis, trailing, extent(bounds, axis) - trailing));
            break;
        }
        case Layout::DockPanel:
            arrange_docked(widget, bounds, children);
            break;
    }
    if (widget.on_arrange) {
        widget.on_arrange(widget);
    }
}

void draw_widget(Widget const& widget, DrawList& list) {
    if (!widget.visible) {
        return;
    }
    if (widget.on_paint) {
        widget.on_paint(widget, list);
    }
    bool const clip = clips_children(widget);
    if (clip) {
        list.push_clip(inset(widget.bounds, widget.padding));
    }
    for (auto const& child : widget.children) {
        draw_widget(*child, list);
    }
    if (clip) {
        list.pop_clip();
    }
}

template <class Node> Node* find_widget(Node& widget, std::string_view id) {
    if (widget.id == id) {
        return &widget;
    }
    for (auto& child : widget.children) {
        if (auto* found = find_widget<Node>(*child, id)) {
            return found;
        }
    }
    return nullptr;
}

using Route = std::vector<Widget*>;

bool find_route(Widget& widget, std::string_view const id, Route& route) {
    if (id.empty() || !widget.visible || !widget.enabled) {
        return false;
    }
    route.push_back(&widget);
    if (widget.id == id) {
        return true;
    }
    for (auto& child : widget.children) {
        if (find_route(*child, id, route)) {
            return true;
        }
    }
    route.pop_back();
    return false;
}

bool hit_route(Widget& widget, Point point, Rect clip, Route& route) {
    if (!widget.visible || !widget.enabled || !clip.contains(point)) {
        return false;
    }
    route.push_back(&widget);
    auto const child_clip = clips_children(widget) ? intersect(clip, inset(widget.bounds, widget.padding)) : clip;
    for (auto& child : widget.children | std::views::reverse) {
        if (hit_route(*child, point, child_clip, route)) {
            return true;
        }
    }
    if (widget.bounds.contains(point) && owns_pointer(widget)) {
        return true;
    }
    route.pop_back();
    return false;
}

void focusable_widgets(Widget& widget, Route& widgets, bool tab_only = true) {
    if (!widget.visible || !widget.enabled) {
        return;
    }
    if (widget.focusable && (!tab_only || widget.tab_stop) && !widget.id.empty()) {
        widgets.push_back(&widget);
    }
    for (auto& child : widget.children) {
        focusable_widgets(*child, widgets, tab_only);
    }
}

Widget* focus_scope(Widget& widget) {
    if (!widget.visible || !widget.enabled) {
        return nullptr;
    }
    for (auto& child : widget.children | std::views::reverse) {
        if (auto* nested = focus_scope(*child)) {
            return nested;
        }
    }
    return widget.trap_focus ? &widget : nullptr;
}

void update_effective_state(Widget& widget, Rect clip, bool enabled) {
    widget.visible_bounds = widget.visible ? intersect(widget.bounds, clip) : Rect{};
    widget.effectively_enabled = enabled && widget.enabled && widget.visible;
    auto const child_clip = clips_children(widget) ? intersect(clip, inset(widget.bounds, widget.padding)) : clip;
    for (auto& child : widget.children) {
        update_effective_state(*child, child_clip, widget.effectively_enabled);
    }
}

void inspect_widget(Widget const& widget, std::string_view parent, Rect clip, bool enabled, bool scroll_ancestor,
                    std::vector<SemanticNode>& output) {
    if (!widget.visible) {
        return;
    }
    enabled = enabled && widget.enabled;
    if (!widget.id.empty()) {
        auto actions = widget.actions;
        if (widget.focusable && std::ranges::find(actions, Action::Focus) == actions.end()) {
            actions.push_back(Action::Focus);
        }
        if (widget.focusable && scroll_ancestor && !std::ranges::contains(actions, Action::ScrollIntoView)) {
            actions.push_back(Action::ScrollIntoView);
        }
        auto capabilities = widget.semantics;
        auto value = widget.value;
        if (widget.layout == Layout::ScrollView) {
            auto const axis = widget.orientation;
            auto&      scroll = capabilities.scroll.emplace();
            auto&      dimension = axis == Axis::Horizontal ? scroll.horizontal : scroll.vertical;
            dimension = {widget.scroll_offset, widget.content_extent, extent(inset(widget.bounds, widget.padding), axis)};
            actions.insert(actions.end(), {Action::Scroll, Action::SetScrollPercent});
        }
        if (widget.on_inspect) {
            widget.on_inspect(widget, capabilities, value);
        }
        output.push_back({.id = widget.id,
                          .parent_id = std::string(parent),
                          .role = widget.role,
                          .label = widget.label,
                          .value = std::move(value),
                          .bounds = intersect(widget.bounds, clip),
                          .enabled = enabled,
                          .focused = widget.focused,
                          .actions = std::move(actions),
                          .capabilities = std::move(capabilities),
                          .target_id = widget.target_id});
        parent = widget.id;
    }
    auto const append_virtual = [&](VirtualItems position) {
        if (!widget.append_virtual_semantics) {
            return;
        }
        auto const start = output.size();
        widget.append_virtual_semantics(position, output);
        for (auto& virtual_item : std::span(output).subspan(start)) {
            virtual_item.enabled = enabled && virtual_item.enabled;
        }
    };
    auto const child_clip = clips_children(widget) ? intersect(clip, inset(widget.bounds, widget.padding)) : clip;
    append_virtual(VirtualItems::BeforeRealized);
    for (auto const& child : widget.children) {
        inspect_widget(*child, parent, child_clip, enabled, scroll_ancestor || widget.layout == Layout::ScrollView || widget.on_reveal,
                       output);
    }
    append_virtual(VirtualItems::AfterRealized);
}

InputReply send(Widget* widget, InputEvent const& event) {
    return widget && widget->on_input ? widget->on_input(*widget, event) : InputReply::Ignored;
}

bool reveal(Widget& widget, Rect target) {
    auto const  axis = widget.orientation;
    auto const  area = inset(widget.bounds, widget.padding);
    auto const  top = start(area, axis);
    auto const  size = extent(area, axis);
    auto const  position = start(target, axis);
    auto const  end = position + extent(target, axis);
    auto const  offset = widget.scroll_offset;
    float const difference = position < top || extent(target, axis) >= size ? position - top : std::max(0.0F, end - top - size);
    widget.scroll_offset = std::clamp(offset + difference, 0.0F, std::max(0.0F, widget.content_extent - size));
    return offset != widget.scroll_offset;
}
} // namespace

Rect intersect(Rect first, Rect second) {
    float const x = std::max(first.x, second.x);
    float const y = std::max(first.y, second.y);
    return {.x = x,
            .y = y,
            .width = std::max(0.0F, std::min(first.right(), second.right()) - x),
            .height = std::max(0.0F, std::min(first.bottom(), second.bottom()) - y)};
}

std::optional<Point> semantic_pair(std::wstring_view value) {
    std::wistringstream input{std::wstring(value)};
    input.imbue(std::locale::classic());
    Point point;
    if (!(input >> point.x >> point.y) || !(input >> std::ws).eof() || !std::isfinite(point.x) || !std::isfinite(point.y)) {
        return std::nullopt;
    }
    return point;
}

std::optional<Point> scroll_destination(ScrollSemantics const& scroll, Action action, std::wstring_view value) {
    auto const input = semantic_pair(value);
    if (!input || (action != Action::Scroll && action != Action::SetScrollPercent)) {
        return std::nullopt;
    }
    auto seek = [action](ScrollAxis const& axis, float change) -> std::optional<float> {
        auto const maximum = std::max(0.F, axis.extent - axis.viewport);
        if (action == Action::Scroll) {
            return std::clamp(axis.offset + change, 0.F, maximum);
        }
        if (change == -1.F) {
            return axis.offset;
        }
        if (change < 0.F || change > 100.F || maximum == 0.F) {
            return std::nullopt;
        }
        return maximum * change / 100.F;
    };
    auto const x = seek(scroll.horizontal, input->x);
    auto const y = seek(scroll.vertical, input->y);
    return x && y ? std::optional(Point{*x, *y}) : std::nullopt;
}

void DrawList::clear() {
    commands_.clear();
    clips_.clear();
}

void DrawList::append(DrawList const& source, Rect destination) {
    if (!finite_rect(destination)) {
        return;
    }
    auto const viewport = intersect(clip(), destination);
    if (&source == this || viewport.empty()) {
        return;
    }
    for (auto const& input : source.commands()) {
        auto item = input;
        item.bounds.x += destination.x;
        item.bounds.y += destination.y;
        item.clip.x += destination.x;
        item.clip.y += destination.y;
        item.clip = intersect(viewport, item.clip);
        if (finite_rect(item.bounds) && !intersect(item.bounds, item.clip).empty()) {
            commands_.push_back(std::move(item));
        }
    }
}

Rect DrawList::clip() const { return clips_.empty() ? unbounded : clips_.back(); }

void DrawList::push_clip(Rect bounds) { clips_.push_back(finite_rect(bounds) ? intersect(clip(), bounds) : Rect{}); }

void DrawList::pop_clip() {
    if (!clips_.empty()) {
        clips_.pop_back();
    }
}

bool DrawList::visible(Rect bounds, Color color) const {
    return color.a > 0.0F && finite_rect(bounds) && !intersect(bounds, clip()).empty();
}

void DrawList::rectangle(Rect bounds, Color color, float const radius, Color stroke) {
    if (visible(bounds, color) || visible(bounds, stroke)) {
        auto const maximum = std::min(bounds.width, bounds.height) * .5F;
        commands_.push_back({.type = DrawType::Rectangle,
                             .bounds = bounds,
                             .clip = clip(),
                             .color = color,
                             .radius = std::isnan(radius) ? 0.0F : std::clamp(radius, 0.0F, maximum),
                             .stroke = stroke});
    }
}

void DrawList::image(Rect bounds, TextureId texture, Rect uv, Color color, float const radius) {
    if (texture && finite_rect(uv) && visible(bounds, color)) {
        auto const maximum = std::min(bounds.width, bounds.height) * .5F;
        commands_.push_back({.type = DrawType::Image,
                             .bounds = bounds,
                             .clip = clip(),
                             .color = color,
                             .texture = texture,
                             .uv = uv,
                             .radius = std::isnan(radius) ? 0.0F : std::clamp(radius, 0.0F, maximum)});
    }
}

void DrawList::text(Rect bounds, std::wstring_view const text, StyleRef style, Color color, TextOverflow overflow) {
    this->text(bounds, text, TextRequest{.style = std::move(style), .overflow = overflow}, color);
}

void DrawList::text(Rect bounds, std::wstring_view const text, TextRequest request, Color color) {
    if (!text.empty() && request.style && std::isfinite(request.style->effective_em_dip) && request.style->effective_em_dip > 0.0F &&
        visible(bounds, color)) {
        commands_.push_back({.type = DrawType::Text,
                             .bounds = bounds,
                             .clip = clip(),
                             .color = color,
                             .text = std::wstring(text),
                             .text_request = std::move(request)});
    }
}

void DrawList::symbol(Rect bounds, wchar_t const codepoint, float const token_em_dip, Color color, std::wstring_view const fallback_label) {
    if (codepoint == L'\0' || !std::isfinite(token_em_dip) || token_em_dip <= 0.0F || !visible(bounds, color)) {
        return;
    }
    auto const resolved = resolve_symbol_glyph(codepoint, token_em_dip, true);
    if (resolved.has_glyph && resolved.style) {
        this->text(bounds, std::wstring_view(&codepoint, 1ULL), resolved.style, color, TextOverflow::Clip);
        return;
    }
    // Never send private-use icon code points through an interface text font.
    if (!fallback_label.empty()) {
        this->text(bounds, fallback_label, resolve_text_style(TextRole::Caption), color, TextOverflow::Ellipsis);
        return;
    }
    float const side = std::max(4.F, std::min({token_em_dip * .65F, bounds.width * .6F, bounds.height * .6F}));
    Rect const  glyph_box{bounds.x + (bounds.width - side) * .5F, bounds.y + (bounds.height - side) * .5F, side, side};
    switch (static_cast<unsigned>(codepoint)) {
        case 0xe710U: { // Plus
            float const t = std::max(1.2F, side * .16F);
            rectangle({glyph_box.x, glyph_box.y + (side - t) * .5F, side, t}, color);
            rectangle({glyph_box.x + (side - t) * .5F, glyph_box.y, t, side}, color);
            break;
        }
        case 0xe8bbU: { // Close
            float const t = std::max(1.2F, side * .2F);
            rectangle({glyph_box.x + side * .15F, glyph_box.y + (side - t) * .5F, side * .7F, t}, color);
            break;
        }
        case 0xe70dU:   // ChevronDown
        case 0xe76cU: { // ChevronRight
            float const dot = std::max(2.F, side * .36F);
            rectangle({bounds.x + (bounds.width - dot) * .5F, bounds.y + (bounds.height - dot) * .5F, dot, dot}, color, dot * .5F);
            break;
        }
        default:
            rectangle(glyph_box, Color{.r = color.r, .g = color.g, .b = color.b, .a = color.a * .22F}, 2.F, color);
            break;
    }
}

StyleRef UiStyle::icon(float token_em_dip, bool center) const { return resolve_icon_style(token_em_dip, center, profile); }

StyleRef UiStyle::override_role(TextRole r, RoleOverride const& over) const {
    return resolve_text_style(r, profile, nullptr, &over, system_scale);
}

Rect UiStyle::field_interior(Rect bounds) const noexcept {
    float const inset_x = metrics.field_inset_x;
    return {.x = bounds.x + inset_x, .y = bounds.y, .width = std::max(0.0F, bounds.width - 2.0F * inset_x), .height = bounds.height};
}

float UiStyle::control_height() const noexcept {
    float const text_env = std::ceil(line_height(TextRole::Control) + 2.0F * (metrics.min_padding_y + 1.0F));
    return std::max({metrics.control_pitch, metrics.input_floor, text_env});
}

float UiStyle::inspector_row_height() const noexcept {
    float const text_env = std::ceil(line_height(TextRole::Control) + 2.0F * metrics.min_padding_y);
    return std::max({metrics.inspector_pitch, metrics.input_floor, text_env});
}

float UiStyle::folder_row_height() const noexcept {
    float const text_env = std::ceil(line_height(TextRole::Control) + 2.0F * metrics.min_padding_y - 1.0F);
    return std::max({metrics.folder_pitch, metrics.input_floor, text_env});
}

float UiStyle::caption_height(float nominal) const noexcept {
    float const title_env = std::ceil(line_height(TextRole::Title) + 2.0F * (metrics.min_padding_y + 4.0F));
    return std::max({nominal, control_height() + 12.0F, title_env});
}

UiStyle make_ui_style(Theme const& theme, TypographyProfile const& profile, std::optional<float> explicit_system_scale) {
    UiStyle out;
    out.theme = theme;
    out.profile = profile;
    out.density = profile.density;
    out.metrics = density_metrics(profile.density);
    out.metrics.input_floor = std::max(0.0F, profile.input_target_floor);
    out.system_scale = explicit_system_scale.value_or(system_text_scale());
    for (std::size_t i = 0ULL; i < text_role_count; ++i) {
        auto const r = static_cast<TextRole>(i);
        out.roles[i] = resolve_text_style(r, profile, nullptr, nullptr, out.system_scale);
        out.line_heights[i] = role_line_height(out.roles[i]);
    }
    return out;
}

std::shared_ptr<UiStyle const> make_shared_ui_style(Theme const& theme, TypographyProfile const& profile,
                                                    std::optional<float> explicit_system_scale) {
    return std::make_shared<UiStyle const>(make_ui_style(theme, profile, explicit_system_scale));
}

std::shared_ptr<UiStyle const> default_ui_style() {
    static std::mutex                     mutex;
    static std::uint64_t                  cached_gen = 0;
    static float                          cached_sys_scale = 0.F;
    static std::shared_ptr<UiStyle const> cached;
    auto const                            gen = font_catalog_generation();
    auto const                            sys = system_text_scale();
    std::scoped_lock const                lock(mutex);
    if (!cached || cached_gen != gen || cached_sys_scale != sys) {
        cached = make_shared_ui_style({}, {}, sys);
        cached_gen = gen;
        cached_sys_scale = sys;
    }
    return cached;
}

Widget& Widget::add(Widget child) { return *children.emplace_back(std::make_unique<Widget>(std::move(child))); }

Tree::Tree() { root_.role = Role::Window; }

void Tree::replace(Widget root) {
    Route route;
    auto* scope = focus_scope(root);
    auto  eligible = [&] { return !scope || std::ranges::contains(route, scope); };
    auto  compatible = [](Widget const* previous, Widget const* next) {
        if (!previous || !next) {
            return true;
        }
        if (!previous->target_id.empty() || !next->target_id.empty()) {
            return previous->target_id == next->target_id && previous->role == next->role;
        }
        return previous->role == next->role || previous->role == Role::None || next->role == Role::None;
    };
    if (!capture_id_.empty()) {
        auto const* old_captured = captured();
        if (!find_route(root, capture_id_, route) || !eligible() || !compatible(old_captured, route.back())) {
            cancel();
        }
    }
    route.clear();
    std::string fallback;
    if (!focus_id_.empty()) {
        auto* old_focused = focused();
        if (!find_route(root, focus_id_, route) || !route.back()->focusable || !eligible() || !compatible(old_focused, route.back())) {
            auto previous = Route{};
            if (find_route(root_, focus_id_, previous)) {
                for (auto* ancestor : previous | std::views::reverse | std::views::drop(1)) {
                    route.clear();
                    if (find_route(root, ancestor->id, route) && route.back()->focusable && eligible() &&
                        compatible(ancestor, route.back())) {
                        fallback = ancestor->id;
                        break;
                    }
                }
            }
            if (old_focused) {
                old_focused->focused = false;
                send(old_focused, {.type = InputType::FocusLost, .canceled = true});
            }
            focus_id_.clear();
            invalidate(Dirty::Paint);
        }
    }
    route.clear();
    if (!hover_id_.empty() && !find_route(root, hover_id_, route)) {
        set_hover(nullptr, pointer_);
    }
    root_ = std::move(root);
    if (auto* widget = captured()) {
        widget->captured = true;
        widget->pressed_clicks = capture_clicks_;
    }
    if (auto* widget = focused()) {
        widget->focused = true;
    }
    if (auto* widget = hovered()) {
        widget->hovered = true;
    }
    fallback_focus_id_ = std::move(fallback);
    invalidate(Dirty::Layout);
}

Widget* Tree::find(std::string_view const id) { return id.empty() ? nullptr : find_widget(root_, id); }

Widget const* Tree::find(std::string_view const id) const { return id.empty() ? nullptr : find_widget(root_, id); }

void Tree::invalidate(Dirty flags) {
    dirty_ = dirty_ | flags;
    if (has(flags, Dirty::Layout) || has(flags, Dirty::Paint)) {
        dirty_ = dirty_ | Dirty::Paint | Dirty::Present;
    }
}

void Tree::clear_dirty(Dirty flags) { dirty_ = static_cast<Dirty>(static_cast<std::uint8_t>(dirty_) & ~static_cast<std::uint8_t>(flags)); }

void Tree::arrange(Rect viewport) {
    measure(root_, {.width = viewport.width, .height = viewport.height});
    arrange_widget(root_, viewport);
    update_effective_state(root_, viewport, true);
    clear_dirty(Dirty::Layout);
    invalidate(Dirty::Paint);
    if (!fallback_focus_id_.empty()) {
        focus(std::exchange(fallback_focus_id_, {}));
    }
}

void Tree::draw(DrawList& list) const {
    list.push_clip(root_.bounds);
    draw_widget(root_, list);
    list.pop_clip();
}

void Tree::set_hover(Widget* widget, Point position) {
    std::string_view const next = widget ? widget->id : std::string_view{};
    if (next == hover_id_) {
        return;
    }
    if (auto* old = hovered()) {
        old->hovered = false;
        send(old, {.type = InputType::PointerLeave, .position = position});
    }
    hover_id_ = next;
    if (widget != nullptr && !hover_id_.empty()) {
        widget->hovered = true;
        send(widget, {.type = InputType::PointerEnter, .position = position});
    }
    invalidate(Dirty::Paint);
}

void Tree::set_capture(Widget* widget) {
    if (auto* old = captured()) {
        old->captured = false;
        old->pressed_clicks = 0;
    }
    if (widget != nullptr && !widget->id.empty()) {
        capture_id_ = widget->id;
        widget->captured = true;
    } else {
        capture_id_.clear();
        splitter_origin_.reset();
        capture_button_ = PointerButton::None;
        capture_clicks_ = 0;
    }
    invalidate(Dirty::Paint);
}

bool Tree::focus(std::string_view const id) {
    if (id == focus_id_) {
        return !id.empty();
    }
    Route route;
    if (!id.empty()) {
        if (!find_route(root_, id, route) || !route.back()->focusable) {
            return false;
        }
        if (auto* scope = focus_scope(root_); scope && !std::ranges::contains(route, scope)) {
            return false;
        }
    }
    if (auto* old = focused()) {
        old->focused = false;
        send(old, {.type = InputType::FocusLost});
    }
    focus_id_ = id;
    if (!route.empty()) {
        route.back()->focused = true;
        reveal_target(route);
        send(route.back(), {.type = InputType::FocusGained});
    }
    invalidate(Dirty::Paint);
    return true;
}

bool Tree::move_focus(bool const reverse) {
    Route widgets;
    auto* scope = focus_scope(root_);
    focusable_widgets(scope ? *scope : root_, widgets);
    if (widgets.empty()) {
        return false;
    }
    auto const current = std::ranges::find(widgets, focused());
    auto const index = static_cast<std::size_t>(current - widgets.begin());
    auto const next = reverse ? (index == 0ULL ? widgets.size() - 1ULL : index - 1ULL) : (index + 1ULL) % widgets.size();
    return focus(widgets[current == widgets.end() && !reverse ? 0ULL : next]->id);
}

void Tree::reveal_target(Route const& route) {
    for (auto it = std::next(route.rbegin()); it != route.rend(); ++it) {
        if ((*it)->layout == Layout::ScrollView && reveal(**it, route.back()->bounds)) {
            arrange(root_.bounds);
        } else if ((*it)->on_reveal && (*it)->on_reveal(**it, route.back()->bounds)) {
            invalidate(Dirty::Layout);
        }
    }
}

void Tree::cancel() {
    if (auto* widget = captured()) {
        if (splitter_origin_) {
            widget->splitter_fraction = *splitter_origin_;
            invalidate(Dirty::Layout);
        }
        send(widget, {.type = InputType::PointerCancel, .position = pointer_, .button = capture_button_});
        set_capture(nullptr);
    }
    capture_button_ = PointerButton::None;
}

bool Tree::dispatch_route(Route const& route, InputEvent const& input) {
    auto event = input;
    for (auto* widget : route | std::views::reverse) {
        switch (send(widget, event)) {
            case InputReply::Capture:
                if (event.type == InputType::PointerDown && !widget->id.empty() && !captured()) {
                    set_capture(widget);
                    capture_button_ = event.button;
                    widget->pressed_clicks = capture_clicks_ = event.clicks;
                }
                invalidate(Dirty::Paint);
                return true;
            case InputReply::Release:
                if (widget == captured()) {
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
        if (event.type == InputType::Wheel) {
            auto scroll = [&](Axis axis, float& detents, float sign) {
                auto const delta = sign * detents * scroll_step;
                if (delta == 0.F) {
                    return;
                }
                float moved = 0.F;
                if (widget->on_scroll) {
                    moved = widget->on_scroll(*widget, axis, delta);
                } else if (widget->layout == Layout::ScrollView && widget->orientation == axis) {
                    auto const offset = widget->scroll_offset;
                    auto const viewport = inset(widget->bounds, widget->padding);
                    auto const limit = std::max(0.F, widget->content_extent - extent(viewport, axis));
                    widget->scroll_offset = std::clamp(offset + delta, 0.F, limit);
                    moved = widget->scroll_offset - offset;
                    if (moved != 0.F) {
                        invalidate(Dirty::Layout);
                    }
                }
                detents -= moved / (sign * scroll_step);
                if (std::abs(detents) < .0001F) {
                    detents = 0.F;
                }
            };
            scroll(Axis::Vertical, event.wheel, -1.F);
            scroll(Axis::Horizontal, event.wheel_horizontal, 1.F);
            if (event.wheel == 0.F && event.wheel_horizontal == 0.F) {
                return input.wheel != 0.F || input.wheel_horizontal != 0.F;
            }
        }
        if (widget->layout == Layout::Splitter && !widget->id.empty()) {
            if (auto const children = active_children(*widget); children.size() == 2ULL) {
                auto const  axis = widget->orientation;
                auto const  bounds = inset(widget->bounds, widget->padding);
                float const gap = layout_gap(*widget);
                float const position = split_position(*widget, bounds, *children[0ULL], *children[1ULL]);
                float const offset = coordinate(event.position, axis) - start(bounds, axis);
                if (event.type == InputType::PointerDown && event.button == PointerButton::Left && !captured() && offset >= position &&
                    offset < position + gap) {
                    set_capture(widget);
                    capture_button_ = event.button;
                    splitter_origin_ = widget->splitter_fraction;
                    return true;
                }
                if (float const available = extent(bounds, axis) - gap;
                    event.type == InputType::PointerMove && widget == captured() && available > 0.0F) {
                    widget->splitter_fraction = std::clamp((offset - gap / 2.0F) / available, 0.0F, 1.0F);
                    invalidate(Dirty::Layout);
                    return true;
                }
            }
        }
        if (widget->block_input && (event.type == InputType::PointerMove || event.type == InputType::PointerDown ||
                                    event.type == InputType::PointerUp || event.type == InputType::Wheel)) {
            return true;
        }
    }
    return event.wheel != input.wheel || event.wheel_horizontal != input.wheel_horizontal;
}

bool Tree::dispatch(InputEvent const& event) {
    Route route;
    switch (event.type) {
        case InputType::FocusLost:
            cancel();
            if (!focus_id_.empty()) {
                restore_focus_id_ = focus_id_;
            }
            focus({});
            return false;
        case InputType::FocusGained:
            if (!restore_focus_id_.empty() && !focused()) {
                focus(std::exchange(restore_focus_id_, {}));
            }
            return false;
        case InputType::PointerCancel: {
            bool const was_captured = captured() != nullptr;
            cancel();
            return was_captured;
        }
        case InputType::PointerLeave:
            set_hover(nullptr, event.position);
            return false;
        case InputType::KeyDown:
        case InputType::KeyUp:
        case InputType::Text:
        case InputType::CompositionUpdate:
        case InputType::CompositionCommit:
        case InputType::CompositionEnd:
            if (event.type == InputType::KeyDown && event.key == escape_key && captured()) {
                cancel();
                return true;
            }
            find_route(root_, focus_id_, route);
            if (auto* scope = focus_scope(root_); scope && !std::ranges::contains(route, scope)) {
                route.clear();
            }
            if (dispatch_route(route, event)) {
                return true;
            }
            if (event.type == InputType::KeyDown && event.key == tab_key && !event.alt && !event.control && move_focus(event.shift)) {
                return true;
            }
            return focus_scope(root_) != nullptr;
        case InputType::PointerMove:
        case InputType::PointerDown:
        case InputType::PointerUp:
        case InputType::Wheel:
            break;
        default:
            return false;
    }

    pointer_ = event.position;
    hit_route(root_, event.position, root_.bounds, route);
    if (auto* capture = captured()) {
        capture->pointer_inside = std::ranges::contains(route, capture);
        if ((event.type == InputType::PointerDown || event.type == InputType::PointerUp) && event.button != capture_button_) {
            return true;
        }
    }
    if (event.type != InputType::Wheel) {
        set_hover(route.empty() ? nullptr : route.back(), event.position);
    }
    if (event.type == InputType::PointerDown && !captured()) {
        auto const focusable =
            std::find_if(route.rbegin(), route.rend(), [](Widget const* widget) { return widget->focusable && !widget->id.empty(); });
        if (focusable != route.rend()) {
            focus((*focusable)->id);
        } else if (route.empty() || !route.back()->preserve_focus_on_pointer_down) {
            focus({});
        }
    }
    if (captured() && event.type != InputType::Wheel) {
        route.clear();
        find_route(root_, capture_id_, route);
    }
    bool const was_captured = captured() != nullptr;
    bool const handled = dispatch_route(route, event);
    if (event.type == InputType::PointerUp && was_captured && (capture_button_ == PointerButton::None || event.button == capture_button_)) {
        if (captured()) {
            set_capture(nullptr);
        }
        return true;
    }
    return handled;
}

std::vector<SemanticNode> Tree::semantics() const {
    std::vector<SemanticNode> nodes;
    inspect_widget(root_, {}, root_.bounds, true, false, nodes);
    return nodes;
}

Widget const* Tree::hit_test(Point point) {
    Route route;
    return hit_route(root_, point, root_.bounds, route) ? route.back() : nullptr;
}

void bind_button(Widget& widget, std::function<void()> activate) {
    bind_clickable(widget, [activate = std::move(activate)](InputEvent const&) { activate(); });
}

void bind_clickable(Widget& widget, Click activate, ClickPolicy policy, Click double_click) {
    widget.focusable = true;
    widget.actions = {Action::Activate, Action::Focus};
    widget.on_input = [activate, double_click = std::move(double_click), policy](Widget& self, InputEvent const& event) {
        if (event.type == InputType::PointerDown && event.button == policy.button) {
            if (event.clicks > 1 && policy.double_on_press && double_click) {
                double_click(event);
                return InputReply::Handled;
            }
            if (policy.activate_on_press) {
                (event.clicks > 1 && double_click ? double_click : activate)(event);
                return InputReply::Handled;
            }
            return InputReply::Capture;
        }
        if (event.type == InputType::PointerUp && event.button == policy.button && self.captured && self.pressed_clicks) {
            if (self.pointer_inside && self.visible_bounds.contains(event.position)) {
                (self.pressed_clicks > 1 && double_click ? double_click : activate)(event);
            }
            return InputReply::Release;
        }
        if (policy.keyboard && event.type == InputType::KeyDown && !event.control && !event.alt && (event.key == 13U || event.key == 32U)) {
            if (!event.repeat || policy.repeat) {
                activate(event);
            }
            return InputReply::Handled;
        }
        return InputReply::Ignored;
    };
    widget.on_action = [activate = std::move(activate)](Widget&, Action action, std::wstring_view) {
        if (action != Action::Activate) {
            return false;
        }
        activate({.type = InputType::KeyDown});
        return true;
    };
}

void bind_drag(Widget& widget, PointerDrag& state, std::function<void(std::optional<Point>)> hover, std::function<void(Point)> drop,
               float threshold, Cursor cursor) {
    auto const resting_cursor = widget.cursor;
    if (state.active) {
        widget.cursor = cursor;
    }
    widget.on_input = [&state, hover = std::move(hover), drop = std::move(drop), click = std::move(widget.on_input), threshold, cursor,
                       resting_cursor](Widget& self, InputEvent const& event) {
        if (event.type == InputType::PointerDown && event.button == PointerButton::Left) {
            if (click) {
                auto const reply = click(self, event);
                if (reply == InputReply::Handled || reply == InputReply::Release) {
                    return reply;
                }
            }
            state = {.origin = event.position};
            return InputReply::Capture;
        }
        if (state.origin && self.captured) {
            if (event.type == InputType::PointerMove) {
                auto const dx = event.position.x - state.origin->x;
                auto const dy = event.position.y - state.origin->y;
                state.active = state.active || dx * dx + dy * dy >= threshold * threshold;
                if (state.active) {
                    self.cursor = cursor;
                    hover(event.position);
                    return InputReply::Handled;
                }
            }
            if (event.type == InputType::PointerCancel || (event.type == InputType::PointerUp && event.button == PointerButton::Left)) {
                bool const was_drag = state.active;
                state = {};
                self.cursor = resting_cursor;
                if (was_drag) {
                    hover(std::nullopt);
                    if (event.type == InputType::PointerUp) {
                        drop(event.position);
                    }
                    return InputReply::Release;
                }
            }
        }
        return click ? click(self, event) : InputReply::Ignored;
    };
}

Cursor Tree::cursor() const {
    if (auto const* widget = captured(); widget && widget->cursor != Cursor::Arrow) {
        return widget->cursor;
    }
    auto const* widget = hovered();
    return widget ? widget->cursor : Cursor::Arrow;
}

bool Tree::perform(std::string_view const id, Action action, std::wstring_view const value) {
    Route route;
    if (!find_route(root_, id, route)) {
        if (find(id)) {
            return false;
        }
        auto const perform_virtual = [&](auto&& recurse, Widget& branch) -> bool {
            return branch.enabled && branch.visible &&
                   ((branch.on_virtual_action && branch.on_virtual_action(id, action, value)) ||
                    std::ranges::any_of(branch.children, [&](auto const& child) { return recurse(recurse, *child); }));
        };
        auto* scope = focus_scope(root_);
        return perform_virtual(perform_virtual, scope ? *scope : root_);
    }
    auto* widget = route.back();
    if (auto* scope = focus_scope(root_); scope && !std::ranges::contains(route, scope)) {
        return false;
    }
    if (action == Action::Focus) {
        return focus(id);
    }
    if (action == Action::ScrollIntoView &&
        std::ranges::any_of(route, [](Widget const* item) { return item->layout == Layout::ScrollView || item->on_reveal; })) {
        reveal_target(route);
        return true;
    }
    if (widget->layout == Layout::ScrollView && (action == Action::Scroll || action == Action::SetScrollPercent)) {
        ScrollSemantics scroll;
        auto const      axis = widget->orientation;
        auto&           current = axis == Axis::Horizontal ? scroll.horizontal : scroll.vertical;
        current = {widget->scroll_offset, widget->content_extent, extent(inset(widget->bounds, widget->padding), axis)};
        if (auto const destination = scroll_destination(scroll, action, value)) {
            widget->scroll_offset = axis == Axis::Horizontal ? destination->x : destination->y;
            arrange(root_.bounds);
            return true;
        }
        return false;
    }
    if (!std::ranges::contains(widget->actions, action)) {
        return false;
    }
    if (widget->on_action && widget->on_action(*widget, action, value)) {
        invalidate(Dirty::Paint);
        return true;
    }
    if (action == Action::ScrollIntoView) {
        reveal_target(route);
        return true;
    }
    return false;
}

IndexRange visible_items(std::size_t count, float const item_extent, float const offset, float const viewport_extent,
                         std::size_t const overscan) {
    if (count == 0ULL || !std::isfinite(item_extent) || item_extent <= 0.0F || !std::isfinite(offset) || !std::isfinite(viewport_extent) ||
        viewport_extent <= 0.0F) {
        return {};
    }
    auto const   index = [count](double const row) { return row < static_cast<double>(count) ? static_cast<std::size_t>(row) : count; };
    double const start = std::max(0.0, static_cast<double>(offset));
    auto const   first = index(std::floor(start / item_extent));
    auto const   last = index(std::ceil((start + viewport_extent) / item_extent));
    return {.begin = first - std::min(first, overscan), .end = last + std::min(count - last, overscan)};
}
} // namespace tajs::ui
