#include "editor/distance_units.h"

#include "editor/scene_tools.h"
#include "engine/core/units.h"

#include <algorithm>

namespace tajs::editor {
float parse_display_distance(std::wstring_view text, DistanceUnit unit) {
    double const     value = scene::parse_finite_number<double>(utf8(text));
    double const     meters = value / distance_units_per_meter(unit);
    constexpr double limit = std::numeric_limits<float>::max();
    // The shortest decimal spelling of the largest float can be just above
    // its exact value. Accept that rounding interval without an overflowing cast.
    constexpr double half_ulp = 0x1p103;
    if (std::abs(meters) >= limit + half_ulp) {
        throw std::invalid_argument("The distance exceeds the supported meter range.");
    }
    auto const result = static_cast<float>(std::clamp(meters, -limit, limit));
    if (result == 0.F && value != 0.) {
        throw std::invalid_argument("The distance is too small to represent in meters.");
    }
    return result;
}

std::optional<float> try_parse_display_distance(std::wstring_view text, DistanceUnit unit) {
    try {
        return parse_display_distance(text, unit);
    } catch (std::invalid_argument const&) {
        return std::nullopt;
    }
}

std::wstring format_display_distance(float meters, DistanceUnit unit) {
    double const scaled = static_cast<double>(meters) * distance_units_per_meter(unit);
    if (std::abs(scaled) <= std::numeric_limits<float>::max()) {
        auto short_value = std::format(L"{}", static_cast<float>(scaled));
        if (parse_display_distance(short_value, unit) == meters) {
            return short_value;
        }
    }
    return std::format(L"{}", scaled);
}

std::wstring canonical_distance(std::wstring_view text, DistanceUnit unit) {
    // Authoring APIs accept bare meters independent of the editor preference.
    return std::format(L"{}", static_cast<double>(parse_display_distance(text, unit)));
}
} // namespace tajs::editor
