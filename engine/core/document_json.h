#pragma once

#include "engine/core/asset_id.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <initializer_list>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <type_traits>

namespace tajs::document_json {
using Json = nlohmann::ordered_json;

inline void require_object(Json const& value) {
    if (!value.is_object()) {
        throw std::invalid_argument("Expected a JSON object.");
    }
}

inline void require_fields(Json const& value, std::initializer_list<std::string_view> fields) {
    require_object(value);
    for (auto field = value.begin(); field != value.end(); ++field) {
        if (std::ranges::find(fields, field.key()) == fields.end()) {
            throw std::invalid_argument(std::format("Unknown document field '{}'.", field.key()));
        }
    }
}

inline void require_array(Json const& value) {
    if (!value.is_array()) {
        throw std::invalid_argument("Expected a JSON array.");
    }
}

template <class Integer = std::uint64_t> Integer read_unsigned(Json const& value) {
    if (!value.is_number_unsigned() || value.get<std::uint64_t>() > std::numeric_limits<Integer>::max()) {
        throw std::invalid_argument("Expected an unsigned integer in range.");
    }
    return static_cast<Integer>(value.get<std::uint64_t>());
}

inline float read_number(Json const& value) {
    if (!value.is_number()) {
        throw std::invalid_argument("Expected a number.");
    }
    auto const number = value.get<double>();
    if (!std::isfinite(number) || std::abs(number) > std::numeric_limits<float>::max()) {
        throw std::invalid_argument("Expected a finite number in range.");
    }
    return static_cast<float>(number);
}

template <class Scalar> void read_field(Json const& object, std::string_view key, Scalar& target) {
    if (auto const field = object.find(key); field != object.end()) {
        if constexpr (std::is_same_v<Scalar, float>) {
            target = read_number(*field);
        } else if constexpr (std::is_same_v<Scalar, bool>) {
            target = field->get<bool>();
        } else {
            target = read_unsigned<Scalar>(*field);
        }
    }
}

inline assets::AssetId read_id(Json const& value) {
    auto const id = assets::parse_asset_id(value.get_ref<std::string const&>());
    if (!id) {
        throw std::invalid_argument("Asset references require a nonzero ID.");
    }
    return id;
}

inline Json parse_json(std::string_view source) { return Json::parse(source.begin(), source.end()); }
} // namespace tajs::document_json
