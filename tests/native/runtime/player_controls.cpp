#include "engine/runtime/player_controls.h"

#include "engine/entity_graph/entity_graph.h"

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>

namespace tajs::runtime {
namespace {
using namespace std::chrono_literals;
using enum core::InputType;

TEST(RuntimePlayerControls, NormalizesPitchedDiagonalMovementAndUsesElapsedTime) {
    PlayerControls controls;
    controls.input({.type = KeyDown, .key = 'W'});
    controls.input({.type = KeyDown, .key = 'D'});
    controls.input({.type = KeyDown, .key = 'E'});
    scene::Camera one_frame{.yaw = .4F, .pitch = .6F, .roll = .25F};
    auto          many_frames = one_frame;
    ASSERT_TRUE(controls.step(one_frame, 1s));
    for (int frame = 0; frame < 10; ++frame) {
        ASSERT_TRUE(controls.step(many_frames, 100ms));
    }

    // Accumulating float positions in ten steps introduces rounding at metre scale.
    constexpr float tolerance = 1e-5F;
    EXPECT_NEAR(std::hypot(one_frame.position.x, one_frame.position.y, one_frame.position.z), 4.F, tolerance);
    EXPECT_NEAR(one_frame.position.x, many_frames.position.x, tolerance);
    EXPECT_NEAR(one_frame.position.y, many_frames.position.y, tolerance);
    EXPECT_NEAR(one_frame.position.z, many_frames.position.z, tolerance);
    EXPECT_FLOAT_EQ(one_frame.yaw, .4F);
    EXPECT_FLOAT_EQ(one_frame.pitch, .6F);
    EXPECT_FLOAT_EQ(one_frame.roll, .25F);
}

TEST(RuntimePlayerControls, AppliesBoostAndCancelsOppositeDirections) {
    PlayerControls controls;
    scene::Camera  camera;
    controls.input({.type = KeyDown, .key = 'W'});
    controls.input({.type = KeyDown, .key = 'S'});
    controls.input({.type = KeyDown, .key = 0x10});
    EXPECT_FALSE(controls.step(camera, 250ms));
    controls.input({.type = KeyUp, .key = 'S'});
    EXPECT_TRUE(controls.step(camera, 250ms));
    EXPECT_FLOAT_EQ(camera.position.z, 3.F);
    controls.input({.type = KeyUp, .key = 0x10});
    EXPECT_TRUE(controls.step(camera, 250ms));
    EXPECT_FLOAT_EQ(camera.position.z, 4.F);
}

TEST(RuntimePlayerControls, ConsumesDragOnceEvenWhenReleasedBetweenFrames) {
    PlayerControls controls;
    scene::Camera  camera{.roll = .2F};
    controls.input({.type = PointerMove, .position = {2, 5}});
    controls.input({.type = PointerDown, .position = {20, 50}, .button = core::PointerButton::Right});
    controls.input({.type = PointerMove, .position = {30, 55}});
    controls.input({.type = PointerMove, .position = {50, 40}});
    controls.input({.type = PointerUp, .position = {50, 40}, .button = core::PointerButton::Right});
    controls.input({.type = PointerMove, .position = {100, 100}});

    EXPECT_TRUE(controls.step(camera, 0ms));
    EXPECT_FLOAT_EQ(camera.yaw, 30.F * .0035F);
    EXPECT_FLOAT_EQ(camera.pitch, 10.F * .0035F);
    EXPECT_FLOAT_EQ(camera.roll, .2F);
    EXPECT_FALSE(controls.step(camera, 1s));
}

TEST(RuntimePlayerControls, CancelsOnFocusOrContextLossAndRequiresFreshPresses) {
    PlayerControls controls;
    scene::Camera  camera;
    controls.input({.type = KeyDown, .key = 'W'});
    controls.input({.type = PointerDown, .button = core::PointerButton::Right});
    controls.input({.type = PointerMove, .position = {30, 20}});
    controls.input({.type = FocusLost});
    controls.input({.type = KeyDown, .key = 'W'});
    EXPECT_FALSE(controls.step(camera, 1s));
    controls.input({.type = FocusGained});
    controls.input({.type = KeyDown, .key = 'W', .repeat = true});
    controls.input({.type = PointerMove, .position = {50, 20}});
    EXPECT_FALSE(controls.step(camera, 1s));

    controls.input({.type = KeyDown, .key = 'W'});
    controls.set_active(false);
    controls.input({.type = KeyDown, .key = 'W'});
    controls.set_active(true);
    EXPECT_FALSE(controls.step(camera, 1s));
    controls.input({.type = KeyDown, .key = 'W'});
    controls.set_active(true);
    EXPECT_TRUE(controls.step(camera, 1s));
    controls.reset();
    EXPECT_FALSE(controls.step(camera, 1s));
    EXPECT_FLOAT_EQ(camera.position.z, 4.F);
}

TEST(RuntimePlayerControls, CancelsPendingLookWhenCaptureIsLost) {
    PlayerControls controls;
    scene::Camera  camera;
    controls.input({.type = PointerDown, .button = core::PointerButton::Right});
    controls.input({.type = PointerMove, .position = {30, 20}});
    controls.input({.type = PointerCancel});
    controls.input({.type = PointerMove, .position = {50, 30}});
    EXPECT_FALSE(controls.step(camera, 1s));

    controls.input({.type = PointerDown, .position = {50, 30}, .button = core::PointerButton::Right});
    controls.input({.type = PointerMove, .position = {60, 30}});
    EXPECT_TRUE(controls.step(camera, 0ms));
    EXPECT_FLOAT_EQ(camera.yaw, 10.F * .0035F);
}

TEST(RuntimePlayerControls, SwitchingLookButtonCancelsDragButPreservesOtherActions) {
    PlayerControls controls({.forward = std::uint32_t{'I'}});
    scene::Camera  camera;
    controls.input({.type = KeyDown, .key = 'I'});
    controls.input({.type = KeyDown, .key = 'N'});
    controls.input({.type = PointerDown, .button = core::PointerButton::Right});
    controls.input({.type = PointerMove, .position = {30, 20}});
    controls.set_look_button(core::PointerButton::Middle);
    controls.input({.type = PointerMove, .position = {40, 10}});
    controls.input({.type = PointerMove, .position = {60, 10}});
    EXPECT_TRUE(controls.step(camera, 250ms));
    EXPECT_FLOAT_EQ(camera.position.z, 1.F);
    EXPECT_FLOAT_EQ(camera.yaw, 0.F);
    EXPECT_FLOAT_EQ(camera.pitch, 0.F);
    EXPECT_TRUE(controls.consume_next_clip());
    EXPECT_FALSE(controls.consume_next_clip());

    controls.input({.type = KeyUp, .key = 'I'});
    controls.input({.type = PointerDown, .position = {60, 10}, .button = core::PointerButton::Right});
    controls.input({.type = PointerMove, .position = {70, 10}});
    EXPECT_FALSE(controls.step(camera, 250ms));
    controls.input({.type = PointerDown, .position = {70, 10}, .button = core::PointerButton::Middle});
    controls.input({.type = PointerMove, .position = {80, 10}});
    EXPECT_TRUE(controls.step(camera, 250ms));
    EXPECT_FLOAT_EQ(camera.yaw, 10.F * .0035F);
    EXPECT_FLOAT_EQ(camera.position.z, 1.F);
}

TEST(RuntimePlayerControls, RebindsKeyboardAndMouseActionsWithoutInheritingHeldState) {
    PlayerControls controls;
    scene::Camera  camera;
    controls.input({.type = KeyDown, .key = 'W'});
    controls.input({.type = PointerDown, .button = core::PointerButton::Right});
    controls.input({.type = PointerMove, .position = {30, 20}});
    controls.set_bindings({.forward = core::PointerButton::Left, .look = std::uint32_t{'L'}});
    controls.input({.type = KeyDown, .key = 'W'});
    controls.input({.type = PointerMove, .position = {50, 20}});
    EXPECT_FALSE(controls.step(camera, 1s));

    controls.input({.type = PointerDown, .position = {50, 20}, .button = core::PointerButton::Left});
    EXPECT_TRUE(controls.step(camera, 250ms));
    EXPECT_FLOAT_EQ(camera.position.z, 1.F);
    controls.input({.type = PointerUp, .position = {50, 20}, .button = core::PointerButton::Left});
    controls.input({.type = KeyDown, .key = 'L'});
    controls.input({.type = PointerMove, .position = {60, 20}});
    EXPECT_TRUE(controls.step(camera, 250ms));
    EXPECT_FLOAT_EQ(camera.yaw, 10.F * .0035F);
    EXPECT_FLOAT_EQ(camera.position.z, 1.F);
}
} // namespace
} // namespace tajs::runtime
