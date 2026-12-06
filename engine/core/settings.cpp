#include "engine/core/settings.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <format>
#include <ranges>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace tajs::core
    {
    namespace
        {
        std::string_view trim(std::string_view value)
            {
            constexpr std::string_view whitespace = " \t\r\n";
            auto const                 first      = value . find_first_not_of(whitespace);
            return first == value . npos ? std::string_view{} : value . substr(first, value . find_last_not_of(whitespace) - first + 1U);
            }

        std::string_view choice_text(SettingValue const & value)
            {
            auto const * choice = std::get_if <std::string>(&value);
            if (!choice)
                {
                throw std::logic_error("Setting choices require text values.");
                }
            return *choice;
            }

        std::string range_text(SettingDefinition const & definition, SettingRange range)
            {
            auto const format_bound = [&](long double bound)
                {
                if (std::holds_alternative <float>(definition . default_value))
                    {
                    return std::format("{}", static_cast <float>(bound));
                    }
                return std::format("{}", bound);
                };
            auto const minimum = format_bound(range . minimum);
            if (!range . maximum)
                {
                return std::format("{} {}", range . include_minimum ? "at least" : "above", minimum);
                }
            return std::format("{}{} to {}", range . include_minimum ? "" : "above ", minimum, format_bound(*range . maximum));
            }
        } // namespace

    void validate_setting_value(SettingDefinition const & definition, SettingValue const & value)
        {
        if (value . index() != definition . default_value . index())
            {
            throw std::invalid_argument(std::format("{} expects a {} value.", definition . label, setting_value_type(definition)));
            }
        if (auto const * range = std::get_if <SettingRange>(&definition . constraint))
            {
            auto const numeric = std::visit(
                                            [](auto const & field) -> long double
                                                {
                                                using T = std::remove_cvref_t <decltype(field)>;
                                                if constexpr (std::is_arithmetic_v <T> && !std::is_same_v <T, bool>)
                                                    {
                                                    return static_cast <long double>(field);
                                                    }
                                                else
                                                    {
                                                    throw std::logic_error("A setting range requires numeric values.");
                                                    }
                                                },
                                            value
                                           );
            if (!std::isfinite(numeric) || numeric < range -> minimum || (range -> maximum && numeric > *range -> maximum) ||
                (!range -> include_minimum && numeric == range -> minimum))
                {
                throw std::invalid_argument(
                                            std::format(
                                                        "{} must be {}{}{}.",
                                                        definition . label,
                                                        range -> maximum ? "in the range " : "",
                                                        range_text(definition, *range),
                                                        definition . unit . empty() ? "" : std::format(" {}", definition . unit)
                                                       )
                                           );
                }
            }
        else if (auto const * choices = std::get_if <SettingChoices>(&definition . constraint))
            {
            if (!std::ranges::contains(*choices, choice_text(value)))
                {
                throw std::invalid_argument(
                                            std::format("{} must be one of {}.", definition . label, format_setting_constraint(definition))
                                           );
                }
            }
        else if (std::holds_alternative <SettingPathRule>(definition . constraint))
            {
            auto const & path = std::get <std::filesystem::path>(value);
                if (!path . empty() && (!path . is_absolute() || std::ranges::any_of(path . native(), [](wchar_t c) { return c < L' '; })))
                {
                throw std::invalid_argument(std::format("{} must be an absolute directory path or empty.", definition . label));
                }
            }
        }

    SettingValue parse_setting_value(SettingDefinition const & definition, std::string_view text)
        {
        auto const value = std::visit(
                                      [&](auto const & default_value) -> SettingValue
                                          {
                                          using T = std::remove_cvref_t <decltype(default_value)>;
                                          if constexpr (std::is_same_v <T, std::filesystem::path>)
                                              {
                                              return T(std::u8string(text . begin(), text . end()));
                                              }
                                          else if constexpr (std::is_same_v <T, std::string>)
                                              {
                                              return T(text);
                                              }
                                          else if constexpr (std::is_same_v <T, bool>)
                                              {
                                              text = trim(text);
                                              if (text == "true" || text == "false")
                                                  {
                                                  return text == "true";
                                                  }
                                              throw std::invalid_argument(std::format("{} expects true or false.", definition . label));
                                              }
                                          else
                                              {
                                              text = trim(text);
                                              if (text . starts_with('+'))
                                                  {
                                                  text . remove_prefix(1U);
                                                  if (text . starts_with('-'))
                                                      {
                                                      text = {};
                                                      }
                                                  }
                                              if (!text . empty())
                                                  {
                                                  T          number{};
                                                  auto const end               = text . data() + text . size();
                                                  auto const [position, error] = std::from_chars(text . data(), end, number);
                                                  if (error == std::errc{} && position == end)
                                                      {
                                                      return number;
                                                      }
                                                  }
                                              throw std::invalid_argument(
                                                                          std::format(
                                                                                      "{} expects a {} value.",
                                                                                      definition . label,
                                                                                      setting_value_type(definition)
                                                                                     )
                                                                         );
                                              }
                                          },
                                      definition . default_value
                                     );
        validate_setting_value(definition, value);
        return value;
        }

    std::string format_setting_value(SettingValue const & value)
        {
        return std::visit(
                          [](auto const & field) -> std::string
                              {
                              using T = std::remove_cvref_t <decltype(field)>;
                              if constexpr (std::is_same_v <T, std::filesystem::path>)
                                  {
                                  auto const utf8 = field . generic_u8string();
                                  return {utf8 . begin(), utf8 . end()};
                                  }
                              else if constexpr (std::is_same_v <T, std::string>)
                                  {
                                  return field;
                                  }
                              else
                                  {
                                  return std::format("{}", field);
                                  }
                              },
                          value
                         );
        }

    std::string format_setting_constraint(SettingDefinition const & definition)
        {
        if (auto const * range = std::get_if <SettingRange>(&definition . constraint))
            return range_text(definition, *range);
        if (auto const * choices = std::get_if <SettingChoices>(&definition . constraint))
            {
            std::string result;
            for (auto const item : *choices)
                {
                if (!result . empty())
                    {
                    result += ", ";
                    }
                result += item;
                }
            return result;
            }
        return std::holds_alternative <SettingPathRule>(definition . constraint) ? "absolute or empty" : "";
        }

    std::string format_setting_scopes(SettingScopeMask scopes)
        {
        constexpr std::array names{
                std::pair{SettingScope::Editor, "editor"},
                std::pair{SettingScope::Engine, "engine"},
                std::pair{SettingScope::Project, "project"},
                std::pair{SettingScope::QualityProfile, "quality_profile"},
                std::pair{SettingScope::Level, "level"},
                std::pair{SettingScope::Platform, "platform"},
                std::pair{SettingScope::Build, "build"},
                std::pair{SettingScope::Session, "session"}
                };
        std::string result;
        for (auto const & [scope, name] : names)
            {
            if ((scopes & static_cast <SettingScopeMask>(scope)) == 0U)
                continue;
            if (!result . empty())
                {
                result += ',';
                }
            result += name;
            }
        return result;
        }

    std::string_view setting_value_type(SettingDefinition const & definition)
        {
        if (std::holds_alternative <SettingChoices>(definition . constraint))
            {
            return "choice";
            }
        constexpr std::array names{"boolean", "integer", "unsigned integer", "unsigned integer", "number", "text", "path"};
        return names . at(definition . default_value . index());
        }
    } // namespace tajs::core
