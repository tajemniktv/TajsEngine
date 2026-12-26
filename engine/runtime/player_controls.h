#pragma once

#include "engine/input/actions.h"

#include <DirectXMath.h>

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
    input::Binding next_clip = std::uint32_t{'N'};
};

// Input for a transient world-space camera. Hosts own focus and pointer capture.
class PlayerControls {
public:
    explicit PlayerControls(PlayerBindings const& bindings = {});

    void set_bindings(PlayerBindings const& bindings);
    void set_look_button(core::PointerButton button);
    void input(core::InputEvent const& event);
    void reset();
    void set_active(bool active);
    [[nodiscard]] bool consume_next_clip();
    [[nodiscard]] bool step(scene::Camera& camera, std::chrono::nanoseconds elapsed);
    // Apply look and return horizontal movement in metres per second. Physics owns translation.
    [[nodiscard]] DirectX::XMFLOAT3 walk(scene::Camera& camera) { return velocity(camera, true); }

private:
    void reset_pointer();
    DirectX::XMFLOAT3 velocity(scene::Camera& camera, bool walking);

    input::Actions             actions_;
    std::optional<core::Point> pointer_;
    core::Point                look_delta_{};
    bool                       next_clip_ = false;
};
} // namespace tajs::runtime
