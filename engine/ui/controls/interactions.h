#pragma once

#include "engine/ui/tajs_ui.h"

#include <type_traits>

namespace tajs::ui {
using ContextAction = std::function<void(Rect)>;
void bind_context(Widget& widget, ContextAction open, std::wstring help = {});
void bind_toggle(Widget& widget, ToggleState state, std::function<void(ToggleState)> change);
void bind_selection_item(Widget& widget, std::string container, bool selected, std::function<bool(Action)> select, bool multiple);

// Re-assess the payload at release since targets can change during a drag.
template <class Payload, class Assess, class Feedback, class Complete>
void bind_drop(Widget& widget, PointerDrag& drag, Payload payload, Assess assess, Feedback feedback, Complete complete,
               float threshold = 5.F) {
    auto shared = std::make_shared<Payload const>(std::move(payload));
    using Decision = std::invoke_result_t<Assess, Payload const&, Point>;
    auto latest = std::make_shared<Decision>();
    bind_drag(
        widget, drag,
        [shared, latest, assess, feedback](std::optional<Point> point) {
            *latest = point ? assess(*shared, *point) : Decision{};
            feedback(point, *latest);
        },
        [shared, assess, complete](Point point) { complete(*shared, point, assess(*shared, point)); }, threshold);
    widget.on_input = [&drag, latest, input = std::move(widget.on_input)](Widget& self, InputEvent const& event) {
        auto const result = input(self, event);
        if (drag.active && event.type == InputType::PointerMove) {
            self.cursor = *latest ? Cursor::DropAllowed : Cursor::DropDenied;
        }
        return result;
    };
}
} // namespace tajs::ui
