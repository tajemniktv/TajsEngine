#pragma once

#include "engine/input/actions.h"

#include <chrono>
#include <cstdint>
#include <optional>

namespace tajs::scene {
struct Camera;
}

namespace tajs::runtime {
struct PlayerBindings {
    input::Binding forward = std::uint32_t{'W'};
    input::Binding backward = std::uint32_t{'S'};
    input::Binding left = std::uint32_t{'A'};
    input::Binding right = std::uint32_t{'D'};
    input::Binding up = std::uint32_t{'E'};
    input::Binding down = std::uint32_t{'Q'};
    input::Binding boost = std::uint32_t{0x10}; // Shift
    input::Binding look = core::PointerButton::Right;
};

// Free flight for a transient world-space camera. Hosts own focus and pointer capture.
class PlayerControls {
public:
    explicit PlayerControls(PlayerBindings const& bindings = {});

    void set_bindings(PlayerBindings const& bindings);
    void input(core::InputEvent const& event);
    void reset();
    void set_active(bool active);
    [[nodiscard]] bool step(scene::Camera& camera, std::chrono::nanoseconds elapsed);

private:
    void reset_pointer();

    input::Actions             actions_;
    std::optional<core::Point> pointer_;
    core::Point                look_delta_{};
};
} // namespace tajs::runtime
