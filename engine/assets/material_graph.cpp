#include "engine/assets/material_graph.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <optional>
#include <stdexcept>
#include <vector>

namespace tajs::assets {
namespace {
using Json = nlohmann::json;
using Color = DirectX::XMFLOAT3;
using Unit = MaterialPropertyUnit;

struct Value {
    MaterialValue data;
    // Literals take their units from a connected parameter or the output.
    std::optional<Unit> unit{};
};

float number(Json const& token) {
    if (!token.is_number() || !std::isfinite(token.get<float>())) {
        throw std::invalid_argument("Expected a finite number.");
    }
    return token.get<float>();
}

Value constant(Json const& token) {
    if (token.is_boolean()) {
        return {token.get<bool>()};
    }
    if (token.is_array() && token.size() == 3) {
        return {Color{number(token[0]), number(token[1]), number(token[2])}};
    }
    return {number(token)};
}

Value read_property(SurfaceMaterial const& source, Json const& token) {
    if (!token.is_string()) {
        throw std::invalid_argument("Read expects a material parameter name.");
    }
    auto const& name = token.get_ref<std::string const&>();
    auto const  found = std::ranges::find(material_properties, name, &MaterialPropertyMetadata::name);
    if (found == material_properties.end() || found->kind == MaterialPropertyKind::Texture) {
        throw std::invalid_argument(std::format("Unknown or texture parameter '{}'.", name));
    }
    auto const property = static_cast<MaterialProperty>(found - material_properties.begin());
    return {material_property_value(source, property), found->unit};
}

float factor(Value const& value) {
    if (value.unit.value_or(Unit::None) != Unit::None || !std::holds_alternative<float>(value.data)) {
        throw std::invalid_argument("Expected a unitless scalar factor.");
    }
    return std::get<float>(value.data);
}

Value blend(Value const& first, Value const& second, float weight) {
    if (weight < 0 || weight > 1 || first.data.index() != second.data.index() || (first.unit && second.unit && first.unit != second.unit)) {
        throw std::invalid_argument("Mix needs matching numeric inputs and a weight between 0 and 1.");
    }
    auto const unit = first.unit ? first.unit : second.unit;
    if (auto const* a = std::get_if<float>(&first.data)) {
        return {std::lerp(*a, std::get<float>(second.data), weight), unit};
    }
    if (auto const* a = std::get_if<Color>(&first.data)) {
        auto const& b = std::get<Color>(second.data);
        return {Color{std::lerp(a->x, b.x, weight), std::lerp(a->y, b.y, weight), std::lerp(a->z, b.z, weight)}, unit};
    }
    throw std::invalid_argument("Mix does not accept toggles.");
}

Value scale(Value const& input, float amount) {
    auto const multiply = [&](float channel) {
        auto const product = channel * amount;
        if (!std::isfinite(product)) {
            throw std::invalid_argument("Scale produced a nonfinite value.");
        }
        return product;
    };
    if (auto const* scalar = std::get_if<float>(&input.data)) {
        return {multiply(*scalar), input.unit};
    }
    if (auto const* color = std::get_if<Color>(&input.data)) {
        return {Color{multiply(color->x), multiply(color->y), multiply(color->z)}, input.unit};
    }
    throw std::invalid_argument("Scale does not accept toggles.");
}

Value evaluate_node(Json const& node, std::span<Value const> previous, SurfaceMaterial const& source) {
    if (!node.is_object() || node.size() != 1) {
        throw std::invalid_argument("Each node needs exactly one operation.");
    }
    auto const& op = node.begin().key();
    auto const& inputs = node.begin().value();
    if (op == "constant") {
        return constant(inputs);
    }
    if (op == "read") {
        return read_property(source, inputs);
    }
    auto const input = [&](std::size_t slot) -> Value const& {
        auto const& index = inputs.at(slot);
        if (!index.is_number_unsigned() || index.get<std::uint64_t>() >= previous.size()) {
            throw std::invalid_argument(std::format("Input {} must reference an earlier node by zero-based index.", slot));
        }
        return previous[index.get<std::size_t>()];
    };
    if (op == "mix" && inputs.is_array() && inputs.size() == 3) {
        return blend(input(0), input(1), factor(input(2)));
    }
    if (op == "scale" && inputs.is_array() && inputs.size() == 2) {
        return scale(input(0), factor(input(1)));
    }
    throw std::invalid_argument(std::format("Unsupported operation or invalid input count for '{}'.", op));
}
} // namespace

MaterialValue evaluate_material_graph(SurfaceMaterial const& source, MaterialProperty target, std::string_view text) {
    auto const&                metadata = material_property_metadata(target);
    std::optional<std::size_t> current;
    try {
        if (text.size() > 16384) {
            throw std::invalid_argument("A material graph may use at most 16 KiB of JSON.");
        }
        auto const graph = Json::parse(text, [](int depth, Json::parse_event_t, Json&) {
            if (depth > 4) {
                throw std::invalid_argument("A material graph must be a flat list of nodes.");
            }
            return true;
        });
        if (!graph.is_object() || graph.size() != 2 || !graph.contains("version") || !graph["version"].is_number_unsigned() ||
            graph["version"] != 1 || !graph.contains("nodes") || !graph["nodes"].is_array() || graph["nodes"].empty() ||
            graph["nodes"].size() > 64) {
            throw std::invalid_argument("Expected version 1 and an array of 1 to 64 nodes.");
        }
        std::vector<Value> values;
        values.reserve(graph["nodes"].size());
        for (auto const& node : graph["nodes"]) {
            current = values.size();
            values.push_back(evaluate_node(node, values, source));
        }
        auto const& result = values.back();
        if (result.unit && *result.unit != metadata.unit) {
            throw std::invalid_argument("The result has incompatible units.");
        }
        // Use the ordinary material property writer for type and range checks.
        auto checked = source;
        static_cast<void>(material_detail::set_value(checked, target, result.data));
        validate_material_parameters(checked);
        return result.data;
    } catch (std::exception const& error) {
        auto const location = current ? std::format(" node {}", *current) : std::string{};
        throw std::invalid_argument(std::format("Material '{}'{} — {}", metadata.name, location, error.what()));
    }
}
} // namespace tajs::assets
