#include "engine/input/actions.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>

namespace tajs::input {
namespace {
using enum core::InputType;

TEST(InputActions, ContextsOwnTheirBindingsAndHeldState) {
    std::array<Binding, 3> const bindings{std::uint32_t{'W'}, core::PointerButton::Left, std::uint32_t{'W'}};
    Actions                      first(bindings);
    Actions                      second(bindings);
    first.input({.type = KeyDown, .key = 'W'});
    first.input({.type = PointerDown, .button = core::PointerButton::Left});
    EXPECT_TRUE(first.held(0));
    EXPECT_TRUE(first.held(1));
    EXPECT_TRUE(first.held(2));
    EXPECT_FALSE(second.held(0));
    EXPECT_FALSE(second.held(1));

    first.input({.type = PointerCancel});
    EXPECT_TRUE(first.held(0));
    EXPECT_FALSE(first.held(1));
    EXPECT_TRUE(first.held(2));
    first.input({.type = KeyUp, .key = 'W', .repeat = true});
    EXPECT_FALSE(first.held(0));
    EXPECT_FALSE(first.held(2));
}

} // namespace
} // namespace tajs::input
