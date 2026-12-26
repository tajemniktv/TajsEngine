#pragma once

#include "engine/core/input_event.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <variant>
#include <vector>

namespace tajs::input {
// A key uses the same code as core::InputEvent::key. The default binding is unassigned.
using Binding = std::variant<std::monostate, std::uint32_t, core::PointerButton>;

// Each context owns its bindings and held state. The caller routes events to that context.
class Actions {
public:
    explicit Actions(std::span<Binding const> bindings);

    // Replace and release one action without disturbing held input for the rest.
    void set_binding(std::size_t action, Binding binding);
    void set_bindings(std::span<Binding const> bindings);
    void input(core::InputEvent const& event);
    void reset();
    void set_active(bool active);
    [[nodiscard]] bool accepts_input() const { return active_ && focused_; }
    [[nodiscard]] bool held(std::size_t action) const { return actions_.at(action).held; }

private:
    struct Action {
        Binding binding;
        bool    held = false;
    };

    void set_held(Binding binding, bool held);

    std::vector<Action> actions_;
    bool                active_ = true;
    bool                focused_ = true;
};
} // namespace tajs::input
