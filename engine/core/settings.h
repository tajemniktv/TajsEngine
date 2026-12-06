#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>

namespace tajs::core
    {
    enum class SettingScope : unsigned
        {
        Editor         = 1U << 0,
        Engine         = 1U << 1,
        Project        = 1U << 2,
        QualityProfile = 1U << 3,
        Level          = 1U << 4,
        Platform       = 1U << 5,
        Build          = 1U << 6,
        Session        = 1U << 7
        };

    using SettingScopeMask = unsigned;

    constexpr SettingScopeMask operator|(SettingScope left, SettingScope right)
        {
        return static_cast <unsigned>(left) | static_cast <unsigned>(right);
        }

    constexpr SettingScopeMask operator|(SettingScopeMask const left, SettingScope right)
        {
        return left | static_cast <unsigned>(right);
        }

    using SettingValue = std::variant <bool, int, unsigned, std::uint64_t, float, std::string, std::filesystem::path>;

    struct SettingRange
        {
        long double                 minimum;
        std::optional <long double> maximum{};
        bool                        include_minimum = true;
        };

    using SettingChoices = std::span <std::string_view const>;

    enum class SettingPathRule { AbsoluteOrEmpty };

    struct SettingDefinition
        {
        std::string_view                                                             key;
        std::string_view                                                             label;
        std::string_view                                                             description;
        SettingScopeMask                                                             scopes;
        SettingValue                                                                 default_value;
        std::string_view                                                             unit{};
        std::variant <std::monostate, SettingRange, SettingChoices, SettingPathRule> constraint{};
        bool                                                                         restart_required = false;
        };

    void             validate_setting_value(SettingDefinition const & definition, SettingValue const & value);
    SettingValue     parse_setting_value(SettingDefinition const & definition, std::string_view text);
    std::string      format_setting_value(SettingValue const & value);
    std::string      format_setting_constraint(SettingDefinition const & definition);
    std::string      format_setting_scopes(SettingScopeMask scopes);
    std::string_view setting_value_type(SettingDefinition const & definition);
    } // namespace tajs::core
