#include "engine/ui/controls/containers.h"

#include <algorithm>
#include <utility>

namespace tajs::ui {
TabStripLayout layout_tab_strip(std::size_t count, std::optional<std::size_t> selected, float available, float minimum_tab,
                                float maximum_tab, float overflow_width) {
    auto const fit = std::max<std::size_t>(1, static_cast<std::size_t>(std::max(0.0F, available) / minimum_tab));
    bool const overflow = count > fit;
    auto const tab_space = std::max(0.0F, available - (overflow ? overflow_width : 0.0F));
    auto const shown = overflow ? std::max<std::size_t>(1, static_cast<std::size_t>(tab_space / minimum_tab)) : count;
    auto const first = overflow && selected ? std::min(*selected, count - shown) : 0;
    auto const width = std::min(maximum_tab, tab_space / static_cast<float>(std::max<std::size_t>(1, shown)));
    return {.visible = {.begin = first, .end = first + shown}, .width = width, .overflow = overflow};
}

void add_modal_backdrop(Widget& root, std::string id, Rect viewport, Color tint) {
    auto const disable = [](auto&& visit, Widget& item) -> void {
        item.enabled = false;
        item.focusable = false;
        item.actions.clear();
        item.on_action = {};
        item.on_input = {};
        for (auto const& child : item.children) {
            visit(visit, *child);
        }
    };
    for (auto const& child : root.children) {
        disable(disable, *child);
    }
    Widget backdrop;
    backdrop.id = std::move(id);
    backdrop.block_input = true;
    backdrop.preserve_focus_on_pointer_down = true;
    backdrop.placement = viewport;
    backdrop.on_paint = [tint](Widget const& self, DrawList& out) { out.rectangle(self.bounds, tint, 9.0F); };
    backdrop.on_input = [](Widget&, InputEvent const&) { return InputReply::Handled; };
    root.add(std::move(backdrop));
}

Widget& add_modal_dialog(Widget& root, std::string id, Rect viewport, Rect dialog, std::wstring title, Theme const& theme) {
    add_modal_backdrop(root, id + ".backdrop", viewport, rgb(0x101019, .72F));
    Widget item;
    item.id = std::move(id);
    item.role = Role::Dialog;
    item.label = std::move(title);
    item.placement = dialog;
    item.block_input = true;
    item.preserve_focus_on_pointer_down = true;
    item.on_paint = [fill = theme.panel, stroke = theme.border](Widget const& self, DrawList& out) {
        auto const b = self.bounds;
        out.rectangle(b, fill, std::min(9.F, std::min(b.width, b.height) * .28F), stroke);
    };
    return root.add(std::move(item));
}

void bind_disclosure(Widget& widget, std::function<void(bool)> expand) {
    widget.actions.push_back(Action::Expand);
    widget.actions.push_back(Action::Collapse);
    widget.on_action = [normal = std::move(widget.on_action), expand = std::move(expand)](Widget& self, Action action,
                                                                                          std::wstring_view value) {
        if (action == Action::Expand || action == Action::Collapse) {
            expand(action == Action::Expand);
            return true;
        }
        return normal && normal(self, action, value);
    };
}

void bind_splitter_drag(Widget& widget, std::optional<Point>& origin, std::function<void()> begin, std::function<void(Point)> move,
                        std::function<void(bool cancel)> finish) {
    widget.on_input = [&origin, begin = std::move(begin), move = std::move(move), finish = std::move(finish)](Widget&           self,
                                                                                                              InputEvent const& event) {
        if (event.type == InputType::PointerDown && event.button == PointerButton::Left) {
            origin = event.position;
            begin();
            return InputReply::Capture;
        }
        if (origin && self.captured && event.type == InputType::PointerMove) {
            move({.x = event.position.x - origin->x, .y = event.position.y - origin->y});
            return InputReply::Handled;
        }
        if (origin && (event.type == InputType::PointerUp || event.type == InputType::PointerCancel)) {
            origin.reset();
            finish(event.type == InputType::PointerCancel);
            return InputReply::Release;
        }
        return InputReply::Ignored;
    };
}

Rect dock_drop_edge(Rect frame, Dock side, float thickness) {
    auto const x = std::clamp(thickness, 0.F, std::max(0.F, frame.width * .5F));
    auto const y = std::clamp(thickness, 0.F, std::max(0.F, frame.height * .5F));
    switch (side) {
        case Dock::Left:
            return {frame.x, frame.y, x, frame.height};
        case Dock::Right:
            return {frame.right() - x, frame.y, x, frame.height};
        case Dock::Top:
            return {frame.x + x, frame.y, frame.width - 2.F * x, y};
        case Dock::Bottom:
            return {frame.x + x, frame.bottom() - y, frame.width - 2.F * x, y};
        case Dock::Fill:
            return frame;
    }
    return {};
}

std::optional<Dock> dock_drop_target(Rect frame, float thickness, std::span<DockDropZone const> zones, Point position) {
    for (auto const& zone : zones) {
        if (zone.tabs.contains(position) || dock_drop_edge(frame, zone.side, thickness).contains(position)) {
            return zone.side;
        }
    }
    return std::nullopt;
}

void DockTabDrag::bind(Widget& tab, Target target, std::function<void()> redraw, std::function<void(Dock, Point)> drop,
                       std::function<void(Point)> undock, std::function<void(std::optional<Point>)> update_hover) {
    auto hover = [this, target, redraw = std::move(redraw), update_hover = std::move(update_hover)](std::optional<Point> position) {
        auto const next = position ? target(*position) : std::nullopt;
        if (std::exchange(preview_, next) != next) {
            redraw();
        }
        if (update_hover) {
            update_hover(position);
        }
    };
    bind_drag(tab, pointer_, std::move(hover),
              [target = std::move(target), drop = std::move(drop), undock = std::move(undock)](Point position) {
                  if (auto const side = target(position)) {
                      drop(*side, position);
                  } else {
                      undock(position);
                  }
              });
}
} // namespace tajs::ui
