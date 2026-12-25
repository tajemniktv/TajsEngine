#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace tajs::core {
struct Point {
    float x = 0;
    float y = 0;
    bool operator==(Point const&) const = default;
};

struct Rect {
    float x = 0;
    float y = 0;
    float width = 0;
    float height = 0;

    [[nodiscard]] constexpr float right() const { return x + width; }
    [[nodiscard]] constexpr float bottom() const { return y + height; }
    [[nodiscard]] bool empty() const { return width <= 0.0F || height <= 0.0F; }
    [[nodiscard]] constexpr bool contains(Point point) const {
        return point.x >= x && point.x < right() && point.y >= y && point.y < bottom();
    }
    bool operator==(Rect const&) const = default;
};

enum class InputType {
    PointerMove,
    PointerDown,
    PointerUp,
    PointerCancel,
    Wheel,
    KeyDown,
    KeyUp,
    Text,
    FocusGained,
    FocusLost,
    PointerEnter,
    PointerLeave,
    CompositionUpdate,
    CompositionCommit,
    CompositionEnd
};

enum class PointerButton { None, Left, Right, Middle, Back, Forward };
enum class Cursor { Arrow, Text, Hand, ResizeHorizontal, ResizeVertical, Grab, DropAllowed, DropDenied };

struct InputEvent {
    InputType         type;
    Point             position{};
    PointerButton     button = PointerButton::None;
    float             wheel = 0; // Positive toward the top, in wheel detents.
    std::uint32_t     key = 0;
    wchar_t           character = L'\0';
    bool              shift = false;
    bool              control = false;
    bool              alt = false;
    unsigned          clicks = 1;
    std::wstring_view text{};
    std::size_t       composition_caret = 0;
    float             wheel_horizontal = 0; // Positive toward the right.
    bool              repeat = false;
    bool              canceled = false;
};

} // namespace tajs::core
