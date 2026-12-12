#include "engine/scene/render_settings.h"

#include "engine/core/document_json.h"

#include <type_traits>

namespace tajs::scene {
namespace {
using namespace document_json;

core::SettingValue read_value(Json const& value, core::SettingValue const& expected) {
    return std::visit(
        [&]<class T>(T const&) -> core::SettingValue {
            if constexpr (std::is_same_v<T, bool>) {
                if (!value.is_boolean()) {
                    throw std::invalid_argument("Expected a boolean render setting.");
                }
                return value.get<bool>();
            } else if constexpr (std::is_same_v<T, unsigned>) {
                return read_unsigned<unsigned>(value);
            } else if constexpr (std::is_same_v<T, float>) {
                return read_number(value);
            } else if constexpr (std::is_same_v<T, std::string>) {
                if (!value.is_string()) {
                    throw std::invalid_argument("Expected a named render method.");
                }
                return value.get<std::string>();
            } else {
                throw std::logic_error("Unsupported render setting storage type.");
            }
        },
        expected);
}

} // namespace

std::string encode_render_settings(RenderSettings const& settings) {
    validate_render_settings(settings);
    auto value = Json::object();
    for (auto const& definition : render_setting_schema()) {
        std::visit(
            [&]<class T>(T const& field) {
                if constexpr (std::is_same_v<T, bool> || std::is_same_v<T, unsigned> || std::is_same_v<T, float> ||
                              std::is_same_v<T, std::string>) {
                    value[definition.key] = field;
                } else {
                    throw std::logic_error("Unsupported render setting storage type.");
                }
            },
            definition.get(settings));
    }
    return value.dump();
}

RenderSettings decode_render_settings(std::string_view const source) {
    auto const value = parse_json(source);
    require_object(value);
    auto const     schema = render_setting_schema();
    RenderSettings settings;
    for (auto item = value.begin(); item != value.end(); ++item) {
        auto const definition = std::ranges::find(schema, item.key(), &RenderSettingDefinition::key);
        if (definition == schema.end()) {
            throw std::invalid_argument("Unknown render setting '" + item.key() + "'.");
        }
        auto const scalar = read_value(*item, definition->default_value);
        core::validate_setting_value(*definition, scalar);
        definition->set(settings, scalar);
    }
    validate_render_settings(settings);
    return settings;
}

} // namespace tajs::scene
