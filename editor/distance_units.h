#pragma once

#include <array>
#include <optional>
#include <string>
#include <string_view>

namespace tajs::editor {
enum class DistanceUnit { Meters, Centimeters, Millimeters };

inline constexpr std::array<std::string_view, 3> distance_unit_names{"m", "cm", "mm"};

[[nodiscard]] constexpr double distance_units_per_meter(DistanceUnit unit) {
    constexpr std::array scales{1., 100., 1000.};
    return scales[static_cast<std::size_t>(unit)];
}

[[nodiscard]] float parse_display_distance(std::wstring_view text, DistanceUnit unit);
[[nodiscard]] std::optional<float> try_parse_display_distance(std::wstring_view text, DistanceUnit unit);
[[nodiscard]] std::wstring format_display_distance(float meters, DistanceUnit unit);
[[nodiscard]] std::wstring canonical_distance(std::wstring_view text, DistanceUnit unit);
} // namespace tajs::editor
