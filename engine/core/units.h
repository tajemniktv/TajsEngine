#pragma once

#include <charconv>
#include <cmath>
#include <format>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>

namespace tajs::scene {
template <class Number = float> inline Number parse_finite_number(std::string_view text) {
    constexpr std::string_view whitespace = " \t\r\n";
    auto const                 first = text.find_first_not_of(whitespace);
    if (first == std::string_view::npos) {
        throw std::invalid_argument("Enter a number for this property.");
    }
    text = text.substr(first, text.find_last_not_of(whitespace) - first + 1U);
    if (text.starts_with('+') && text.size() > 1U && text[1U] != '-') {
        text.remove_prefix(1U);
    }
    auto const end = text.data() + text.size();
    Number     result{};
    if (auto const [parsed, error] = std::from_chars(text.data(), end, result);
        error != std::errc{} || parsed != end || !std::isfinite(result)) {
        throw std::invalid_argument("Enter a finite number for this property.");
    }
    return result;
}

inline float parse_distance_meters(std::string_view text) {
    auto const trim = [](std::string_view const value) {
        constexpr std::string_view whitespace = " \t\r\n";
        auto const                 begin = value.find_first_not_of(whitespace);
        return begin == std::string_view::npos ? std::string_view{} : value.substr(begin, value.find_last_not_of(whitespace) - begin + 1);
    };
    text = trim(text);
    if (text.starts_with('+')) {
        text.remove_prefix(1);
        if (text.starts_with('-')) {
            throw std::runtime_error("Enter a distance in mm, cm, m, or km.");
        }
    }
    if (text.empty()) {
        throw std::runtime_error("Enter a distance in mm, cm, m, or km.");
    }

    double     value;
    auto const end = text.data() + text.size();
    auto const [number_end, result] = std::from_chars(text.data(), end, value);
    if (result != std::errc{} || !std::isfinite(value)) {
        throw std::runtime_error("Enter a finite distance in mm, cm, m, or km.");
    }
    auto const unit = trim(std::string_view(number_end, end));
    double     scale = 1;
    if (unit == "mm") {
        scale = 0.001;
    } else if (unit == "cm") {
        scale = 0.01;
    } else if (unit == "km") {
        scale = 1000;
    } else if (!unit.empty() && unit != "m") {
        throw std::runtime_error("Use mm, cm, m, or km for distances.");
    }
    double const meters = value * scale;
    if (!std::isfinite(meters) || std::abs(meters) > std::numeric_limits<float>::max()) {
        throw std::runtime_error("The distance exceeds the supported meter range.");
    }
    auto const distance = static_cast<float>(meters);
    if (distance == 0 && value != 0) {
        throw std::runtime_error("The distance is too small to represent in meters.");
    }
    return distance;
}

inline std::wstring format_distance_meters(float distance, bool const always_meters = false) {
    if (always_meters) {
        return std::format(L"{} m", distance);
    }
    auto const magnitude = std::abs(distance);
    if (magnitude >= 1000) {
        return std::format(L"{:.6g} km", static_cast<double>(distance) / 1000);
    }
    if (0 < magnitude && magnitude < 0.01F) {
        return std::format(L"{:.6g} mm", static_cast<double>(distance) * 1000);
    }
    if (0 < magnitude && magnitude < 1) {
        return std::format(L"{:.6g} cm", static_cast<double>(distance) * 100);
    }
    return std::format(L"{:.6g} m", distance);
}
} // namespace tajs::scene
