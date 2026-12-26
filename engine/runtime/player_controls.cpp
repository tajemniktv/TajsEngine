#include "engine/runtime/player_controls.h"

#include "engine/entity_graph/entity_graph.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <utility>

namespace tajs::runtime {
namespace {
enum PlayerAction : std::size_t { Forward, Backward, Left, Right, Up, Down, Boost, Look, NextClip, ActionCount };

std::array<input::Binding, ActionCount> action_bindings(PlayerBindings const& bindings) {
    return {bindings.forward, bindings.backward, bindings.left, bindings.right,    bindings.up,
            bindings.down,    bindings.boost,    bindings.look, bindings.next_clip};
}
} // namespace

PlayerControls::PlayerControls(PlayerBindings const& bindings) : actions_(action_bindings(bindings)) {}

void PlayerControls::set_bindings(PlayerBindings const& bindings) {
    actions_.set_bindings(action_bindings(bindings));
    next_clip_ = false;
    reset_pointer();
}

void PlayerControls::set_look_button(core::PointerButton button) {
    actions_.set_binding(Look, button);
    reset_pointer();
}

void PlayerControls::input(core::InputEvent const& event) {
    using enum core::InputType;
    bool const held = actions_.held(NextClip);
    actions_.input(event);
    next_clip_ |= !held && actions_.held(NextClip);
    if (event.type == FocusLost || event.type == PointerCancel) {
        next_clip_ = false;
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
    next_clip_ = false;
    reset_pointer();
}

void PlayerControls::set_active(bool active) {
    actions_.set_active(active);
    if (!active) {
        next_clip_ = false;
        reset_pointer();
    }
}

bool PlayerControls::consume_next_clip() { return std::exchange(next_clip_, false); }

DirectX::XMFLOAT3 PlayerControls::velocity(scene::Camera& camera, bool walking) {
    using namespace DirectX;
    auto const look = std::exchange(look_delta_, {});
    if (look.x != 0 || look.y != 0) {
        constexpr float radians_per_point = .0035F;
        camera.turn(look.x * radians_per_point, -look.y * radians_per_point);
    }

    auto const axis = [&](PlayerAction positive, PlayerAction negative) {
        return static_cast<float>(actions_.held(positive)) - static_cast<float>(actions_.held(negative));
    };
    float const forward = axis(Forward, Backward);
    float const right = axis(Right, Left);
    float const up = walking ? 0.F : axis(Up, Down);
    if (forward == 0 && right == 0 && up == 0) {
        return {};
    }

    auto const world_right = XMVectorSet(std::cos(camera.yaw), 0, -std::sin(camera.yaw), 0);
    auto const world_up = XMVectorSet(0, 1, 0, 0);
    auto const world_forward = walking ? XMVectorSet(std::sin(camera.yaw), 0, std::cos(camera.yaw), 0) : camera.forward();
    auto const direction = world_forward * forward + world_right * right + world_up * up;
    // At a vertical pitch, forward and opposite world up cancel to within float rounding.
    if (XMVectorGetX(XMVector3LengthSq(direction)) <= 1e-8F) {
        return {};
    }
    constexpr float speed_mps = 4.F;
    constexpr float boost_factor = 3.F;
    XMFLOAT3        result;
    XMStoreFloat3(&result, XMVector3Normalize(direction) * (speed_mps * (actions_.held(Boost) ? boost_factor : 1.F)));
    return result;
}

bool PlayerControls::step(scene::Camera& camera, std::chrono::nanoseconds elapsed) {
    using namespace DirectX;
    auto const before_yaw = camera.yaw;
    auto const before_pitch = camera.pitch;
    auto const movement = velocity(camera, false);
    bool const turned = camera.yaw != before_yaw || camera.pitch != before_pitch;
    if (elapsed <= std::chrono::nanoseconds::zero() || (movement.x == 0 && movement.y == 0 && movement.z == 0)) {
        return turned;
    }
    float const seconds = std::chrono::duration<float>(elapsed).count();
    auto const  before_position = camera.position;
    XMStoreFloat3(&camera.position, XMLoadFloat3(&camera.position) + XMLoadFloat3(&movement) * seconds);
    return turned || camera.position.x != before_position.x || camera.position.y != before_position.y ||
           camera.position.z != before_position.z;
}
} // namespace tajs::runtime
