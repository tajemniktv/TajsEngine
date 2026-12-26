#include "engine/input/actions.h"

namespace tajs::input {
Actions::Actions(std::span<Binding const> bindings) { set_bindings(bindings); }

void Actions::set_binding(std::size_t action, Binding binding) { actions_.at(action) = {binding}; }

void Actions::set_bindings(std::span<Binding const> bindings) {
    std::vector<Action> next;
    next.reserve(bindings.size());
    for (auto const& binding : bindings) {
        next.push_back({binding});
    }
    actions_.swap(next);
}

void Actions::set_held(Binding binding, bool held) {
    for (auto& action : actions_) {
        if (action.binding == binding) {
            action.held = held;
        }
    }
}

void Actions::input(core::InputEvent const& event) {
    using enum core::InputType;
    if (event.type == FocusLost) {
        focused_ = false;
        reset();
    } else if (event.type == FocusGained) {
        focused_ = true;
    }
    if (!accepts_input()) {
        return;
    }

    switch (event.type) {
        case KeyDown:
        case KeyUp:
            if (event.key != 0 && (event.type == KeyUp || !event.repeat)) {
                set_held(event.key, event.type == KeyDown);
            }
            break;
        case PointerDown:
        case PointerUp:
            if (event.button != core::PointerButton::None) {
                set_held(event.button, event.type == PointerDown);
            }
            break;
        case PointerCancel:
            for (auto& action : actions_) {
                if (std::holds_alternative<core::PointerButton>(action.binding)) {
                    action.held = false;
                }
            }
            break;
        default:
            break;
    }
}

void Actions::reset() {
    for (auto& action : actions_) {
        action.held = false;
    }
}

void Actions::set_active(bool active) {
    if (active_ != active) {
        active_ = active;
        reset();
    }
}
} // namespace tajs::input
