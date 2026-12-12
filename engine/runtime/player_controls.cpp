#include "engine/runtime/player_controls.h"

#include "engine/entity_graph/entity_graph.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <utility>

namespace tajs::runtime {
namespace {
enum PlayerAction : std::size_t { Forward, Backward, Left, Right, Up, Down, Boost, Look, ActionCount };

std::array<input::Binding, ActionCount> action_bindings(PlayerBindings const& bindings) {
    return {bindings.forward, bindings.backward, bindings.left, bindings.right, bindings.up, bindings.down, bindings.boost, bindings.look};
}
} // namespace

PlayerControls::PlayerControls(PlayerBindings const& bindings) : actions_(action_bindings(bindings)) {}

void PlayerControls::set_bindings(PlayerBindings const& bindings) {
    actions_.set_bindings(action_bindings(bindings));
    reset_pointer();
}

void PlayerControls::input(core::InputEvent const& event) {
    using enum core::InputType;
    actions_.input(event);
    if (event.type == FocusLost || event.type == PointerCancel) {
        reset_pointer();
    }
    if (!actions_.accepts_input()) {
        return;
    }

    switch (event.type) {
        case PointerMove:
            if (pointer_ && actions_.held(Look)) {
                look_delta_.x += event.position.x - pointer_->x;
                look_delta_.y += event.position.y - pointer_->y;
            }
            pointer_ = event.position;
            break;
        case PointerDown:
        case PointerUp:
        case PointerEnter:
            pointer_ = event.position;
            break;
        case PointerLeave:
            pointer_.reset();
            break;
        default:
            break;
    }
}

void PlayerControls::reset_pointer() {
    pointer_.reset();
    look_delta_ = {};
}

void PlayerControls::reset() {
    actions_.reset();
    reset_pointer();
}

void PlayerControls::set_active(bool active) {
    actions_.set_active(active);
    if (!active) {
        reset_pointer();
    }
}

bool PlayerControls::step(scene::Camera& camera, std::chrono::nanoseconds elapsed) {
    using namespace DirectX;
    auto const look = std::exchange(look_delta_, {});
    bool       turned = false;
    if (look.x != 0 || look.y != 0) {
        auto const      before_yaw = camera.yaw;
        auto const      before_pitch = camera.pitch;
        constexpr float radians_per_point = .0035F;
        camera.turn(look.x * radians_per_point, -look.y * radians_per_point);
        turned = camera.yaw != before_yaw || camera.pitch != before_pitch;
    }

    auto const axis = [&](PlayerAction positive, PlayerAction negative) {
        return static_cast<float>(actions_.held(positive)) - static_cast<float>(actions_.held(negative));
    };
    float const forward = axis(Forward, Backward);
    float const right = axis(Right, Left);
    float const up = axis(Up, Down);
    if (elapsed <= std::chrono::nanoseconds::zero() || (forward == 0 && right == 0 && up == 0)) {
        return turned;
    }

    auto const world_right = XMVectorSet(std::cos(camera.yaw), 0, -std::sin(camera.yaw), 0);
    auto const world_up = XMVectorSet(0, 1, 0, 0);
    auto const direction = camera.forward() * forward + world_right * right + world_up * up;
    // At a vertical pitch, forward and opposite world up cancel to within float rounding.
    if (XMVectorGetX(XMVector3LengthSq(direction)) <= 1e-8F) {
        return turned;
    }
    constexpr float speed_mps = 4.F;
    constexpr float boost_factor = 3.F;
    float const     seconds = std::chrono::duration<float>(elapsed).count();
    float const     distance = speed_mps * seconds * (actions_.held(Boost) ? boost_factor : 1.F);
    auto const      before_position = camera.position;
    XMStoreFloat3(&camera.position, XMLoadFloat3(&camera.position) + XMVector3Normalize(direction) * distance);
    return turned || camera.position.x != before_position.x || camera.position.y != before_position.y ||
           camera.position.z != before_position.z;
}
} // namespace tajs::runtime
