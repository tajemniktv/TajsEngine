#include "engine/ui/controls/containers.h"
#include "engine/ui/controls/interactions.h"

#include <algorithm>
#include <utility>
#include <cmath>
#include <cwchar>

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
    add_modal_backdrop(root, id + ".backdrop", viewport, theme.modal_tint);
    Widget item;
    item.id = std::move(id);
    item.role = Role::Dialog;
    item.label = std::move(title);
    item.placement = dialog;
    item.block_input = true;
    item.trap_focus = true;
    item.preserve_focus_on_pointer_down = true;
    item.on_paint = [fill = theme.panel, stroke = theme.border, radius = theme.panel_radius](Widget const& self, DrawList& out) {
        auto const b = self.bounds;
        out.rectangle(b, fill, std::min(radius, std::min(b.width, b.height) * .28F), stroke);
    };
    return root.add(std::move(item));
}

Widget& add_modal_dialog(Widget& root, std::string id, Rect viewport, Rect dialog, std::wstring title, UiStyle const& style) {
    return add_modal_dialog(root, std::move(id), viewport, dialog, std::move(title), style.theme);
}

void bind_disclosure(Widget& widget, std::function<void(bool)> expand) {
    bind_disclosure(widget, widget.value == L"Expanded", std::move(expand));
}

void bind_disclosure(Widget& widget, bool expanded, std::function<void(bool)> expand) {
    widget.semantics.expansion = expanded ? ExpansionState::Expanded : ExpansionState::Collapsed;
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

void bind_resize(Widget& widget, ResizeGesture& gesture, ResizeOptions options, std::function<float()> read, std::function<void(float)> set,
                 std::function<void()> commit) {
    auto adjust = [options, set](float size) { set(std::clamp(size, options.minimum, options.maximum)); };
    widget.cursor = options.axis == Axis::Horizontal ? Cursor::ResizeHorizontal : Cursor::ResizeVertical;
    widget.focusable = true;
    widget.actions = {Action::Focus, Action::SetValue, Action::Increment, Action::Decrement};
    widget.on_inspect = [read, options](Widget const&, Semantics& state, std::wstring&) {
        state.range = RangeSemantics{.value = read(),
                                     .minimum = options.minimum,
                                     .maximum = options.maximum,
                                     .small_change = options.step,
                                     .large_change = options.step * 4.F};
    };
    bind_splitter_drag(
        widget, gesture.origin, [&gesture, read] { gesture.baseline = read(); },
        [&gesture, adjust, options](Point delta) {
            auto const distance = options.axis == Axis::Horizontal ? delta.x : delta.y;
            adjust(gesture.baseline + (options.reverse ? -distance : distance));
        },
        [&gesture, read, adjust, commit](bool cancel) {
            if (cancel) {
                adjust(gesture.baseline);
            } else if (read() != gesture.baseline) {
                commit();
            }
        });
    auto const set_and_commit = [adjust, read, commit](float size) {
        auto const before = read();
        adjust(size);
        if (read() != before) {
            commit();
        }
    };
    auto binding = std::move(widget.on_input);
    widget.on_input = [binding = std::move(binding), set_and_commit, read, options](Widget& self, InputEvent const& event) {
        auto const backward = options.axis == Axis::Horizontal ? 0x25U : 0x26U;
        auto const forward = backward + 2U;
        if (event.type == InputType::KeyDown && !self.captured && !event.alt && !event.control &&
            (event.key == backward || event.key == forward)) {
            auto const delta = event.key == backward ? -options.step : options.step;
            set_and_commit(read() + (options.reverse ? -delta : delta));
            return InputReply::Handled;
        }
        return binding(self, event);
    };
    widget.on_action = [options, set_and_commit, read](Widget&, Action action, std::wstring_view value) {
        float requested = read();
        if (action == Action::Increment || action == Action::Decrement) {
            requested += action == Action::Increment ? options.step : -options.step;
        } else if (action == Action::SetValue) {
            auto const text = std::wstring(value);
            wchar_t*   end = nullptr;
            requested = std::wcstof(text.c_str(), &end);
            if (end == text.c_str() || *end != L'\0' || !std::isfinite(requested) || requested < options.minimum ||
                requested > options.maximum) {
                return false;
            }
        } else {
            return false;
        }
        set_and_commit(requested);
        return true;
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
    bind_drop(
        tab, pointer_, Dock::Fill, [target = std::move(target)](Dock, Point position) { return target(position); },
        [this, redraw = std::move(redraw), update_hover = std::move(update_hover)](std::optional<Point> point, std::optional<Dock> next) {
            if (std::exchange(preview_, next) != next) {
                redraw();
            }
            if (update_hover) {
                update_hover(point);
            }
        },
        [drop = std::move(drop), undock = std::move(undock)](Dock, Point position, std::optional<Dock> side) {
            if (side) {
                drop(*side, position);
            } else {
                undock(position);
            }
        });
}
} // namespace tajs::ui
