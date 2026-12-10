#include "engine/ui/controls/interactions.h"

#include <utility>

namespace tajs::ui {
void bind_context(Widget& widget, ContextAction open, std::wstring help) {
    if (!help.empty()) {
        widget.semantics.help = std::move(help);
    }
    widget.on_input = [input = std::move(widget.on_input), open = std::move(open)](Widget& self, InputEvent const& event) {
        bool const key = event.type == InputType::KeyDown && !event.control && !event.alt &&
                         ((event.key == 0x5d && !event.shift) || (event.key == 0x79 && event.shift));
        if (key || (event.type == InputType::PointerDown && event.button == PointerButton::Right)) {
            if (!event.repeat) {
                open(key ? self.visible_bounds : Rect{event.position.x, event.position.y, 1.F, 1.F});
            }
            return InputReply::Handled;
        }
        return input ? input(self, event) : InputReply::Ignored;
    };
}

void bind_toggle(Widget& widget, ToggleState state, std::function<void(ToggleState)> change) {
    widget.role = Role::Toggle;
    widget.semantics.toggle = state;
    widget.value = state == ToggleState::Mixed ? L"Mixed" : state == ToggleState::On ? L"On" : L"Off";
    bind_button(widget, [state, change = std::move(change)] { change(state == ToggleState::On ? ToggleState::Off : ToggleState::On); });
    widget.actions.push_back(Action::Toggle);
    auto action = std::move(widget.on_action);
    widget.on_action = [action = std::move(action)](Widget& self, Action operation, std::wstring_view value) {
        return action(self, operation == Action::Toggle ? Action::Activate : operation, value);
    };
}

void bind_selection_item(Widget& widget, std::string container, bool selected, std::function<bool(Action)> select, bool multiple) {
    widget.semantics.item = ItemSemantics{.container = std::move(container), .selected = selected};
    widget.actions.push_back(Action::Select);
    if (multiple) {
        widget.actions.insert(widget.actions.end(), {Action::AddToSelection, Action::RemoveFromSelection});
    }
    widget.on_action = [normal = std::move(widget.on_action), select = std::move(select)](Widget& self, Action action,
                                                                                          std::wstring_view value) {
        if (action == Action::Select || action == Action::AddToSelection || action == Action::RemoveFromSelection) {
            return select(action);
        }
        return normal && normal(self, action, value);
    };
}
} // namespace tajs::ui
