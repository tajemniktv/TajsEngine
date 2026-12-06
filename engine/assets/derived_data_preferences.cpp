#include "engine/assets/derived_data_preferences.h"

#include "engine/core/log.h"
#include "engine/platform/atomic_file.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <stdexcept>
#include <type_traits>

namespace tajs::assets
    {
    namespace
        {
        namespace fs = std::filesystem;
        using Json = nlohmann::json;

        constexpr auto                           engine_scope = static_cast <core::SettingScopeMask>(core::SettingScope::Engine);
        const std::array <DerivedDataSetting, 3U> settings{
                {
                {
                {
                "derived_data.enabled",
                "Enable cache",
                "Stores regenerable derived products on disk when enabled.",
                engine_scope,
                DerivedDataPreferences{} . enabled
                },
                &DerivedDataPreferences::enabled
                },
                {
                {
                "derived_data.directory",
                "Cache location",
                "An empty value uses the default local cache directory. TAJSENGINE_DERIVED_DATA overrides the preference.",
                core::SettingScope::Engine | core::SettingScope::Session,
                fs::path{},
                {},
                core::SettingPathRule::AbsoluteOrEmpty
                },
                &DerivedDataPreferences::directory
                },
                {
                {
                "derived_data.budget_bytes",
                "Disk budget",
                "Evicts the least recently used derived products over this limit.",
                engine_scope,
                DerivedDataPreferences{} . budget_bytes,
                "bytes",
                core::SettingRange{1.0L}
                },
                &DerivedDataPreferences::budget_bytes
                }
                }
                };

        std::string_view json_key(const DerivedDataSetting & setting)
            {
            constexpr std::string_view prefix = "derived_data.";
            return setting . key . substr(prefix . size());
            }

        void validate(const DerivedDataPreferences & preferences)
            {
            for (const auto & setting : settings)
                {
                core::validate_setting_value(setting, derived_data_setting_value(preferences, setting));
                }
            }
        } // namespace

    const std::array <DerivedDataSetting, 3U> & derived_data_setting_schema() { return settings; }

    core::SettingValue derived_data_setting_value(const DerivedDataPreferences & preferences, const DerivedDataSetting & setting)
        {
        return std::visit([&](auto member) -> core::SettingValue { return preferences .* member; }, setting . member);
        }

    void set_derived_data_setting(
            DerivedDataPreferences &           preferences,
            const DerivedDataSetting &         setting,
            std::optional <core::SettingValue> value
            )
        {
        const auto & candidate = value ? *value : setting . default_value;
        core::validate_setting_value(setting, candidate);
        std::visit(
                   [&](auto member)
                       {
                       using Field           = std::remove_reference_t <decltype(preferences .* member)>;
                       preferences .* member = std::get <Field>(candidate);
                       },
                   setting . member
                  );
        }

    fs::path derived_data_preferences_path()
        {
        const auto directory = default_local_derived_data_directory();
        if (directory . empty())
            throw std::runtime_error("LOCALAPPDATA is unavailable for engine preferences.");
        return directory . parent_path() / L"engine-preferences.json";
        }

    LoadedDerivedDataPreferences load_derived_data_preferences(const fs::path & path)
        {
        try
            {
            const auto source = path . empty() ? derived_data_preferences_path() : path;
            if (!fs::exists(source))
                return {};
            std::ifstream input(source, std::ios::binary);
            if (!input)
                throw std::runtime_error("The engine preferences file could not be opened.");
            const auto document = Json::parse(input);
            if (document . at("schema_version") != 1)
                throw std::runtime_error("Unsupported engine preferences schema.");
            const auto & cache = document . at("derived_data");
            if (!cache . is_object())
                throw std::runtime_error("The cache settings must be an object.");
            DerivedDataPreferences preferences;
            for (const auto & setting : settings)
                {
                const auto entry = cache . find(json_key(setting));
                if (entry == cache . end())
                    continue;
                const auto value = std::visit(
                                              [&](const auto & default_value) -> core::SettingValue
                                                  {
                                                  using Field = std::remove_cvref_t <decltype(default_value)>;
                                                  if constexpr (std::is_same_v <Field, fs::path>)
                                                      {
                                                      return core::parse_setting_value(setting, entry -> get <std::string>());
                                                      }
                                                  else if constexpr (std::is_same_v <Field, std::uint64_t>)
                                                      {
                                                      if (!entry -> is_number_unsigned())
                                                          throw std::runtime_error(
                                                                                   "The cache budget must be an unsigned integer in bytes."
                                                                                  );
                                                      return entry -> get <Field>();
                                                      }
                                                  else if constexpr (std::is_same_v <Field, bool>)
                                                      {
                                                      return entry -> get <Field>();
                                                      }
                                                  else
                                                      {
                                                      throw std::logic_error("Unsupported cache preference type.");
                                                      }
                                                  },
                                              setting . default_value
                                             );
                set_derived_data_setting(preferences, setting, value);
                }
            return {std::move(preferences), {}};
            }
        catch (const std::exception & error)
            {
            return {{}, error . what()};
            }
        }

    void save_derived_data_preferences(const DerivedDataPreferences & preferences, const fs::path & path)
        {
        validate(preferences);
        const auto destination = path . empty() ? derived_data_preferences_path() : path;
        Json       cache       = Json::object();
        for (const auto & setting : settings)
            {
            std::visit(
                       [&](auto member)
                           {
                           using Field = std::remove_cvref_t <decltype(preferences .* member)>;
                           if constexpr (std::is_same_v <Field, fs::path>)
                               {
                               cache[json_key(setting)] = core::format_setting_value(preferences .* member);
                               }
                           else
                               {
                               cache[json_key(setting)] = preferences .* member;
                               }
                           },
                       setting . member
                      );
            }
        const Json document{{"schema_version", 1}, {"derived_data", std::move(cache)}};
        if (destination . has_parent_path())
            fs::create_directories(destination . parent_path());
        platform::write_atomic_file(destination, [&](std::ostream & output) { output << document . dump(2) << '\n'; });
        }

    DerivedDataOptions effective_derived_data_options(const DerivedDataPreferences & preferences)
        {
        validate(preferences);
        auto directory = derived_data_directory_override() . value_or(
                                                                      preferences . directory . empty() ?
                                                                          default_local_derived_data_directory() :
                                                                          preferences . directory
                                                                     );
        const bool enabled = preferences . enabled && !directory . empty();
        if (!directory . empty())
            directory = fs::absolute(directory) . lexically_normal() . make_preferred();
        return {std::move(directory), preferences . budget_bytes, enabled};
        }

    void initialize_derived_data_preferences()
        {
        const auto loaded = load_derived_data_preferences();
        if (!loaded . diagnostic . empty())
            {
            core::log_format(core::LogLevel::Warning, "settings", "Using default engine preferences: {}", loaded . diagnostic);
            }
        try
            {
            auto options = effective_derived_data_options(loaded . preferences);
            if (options . enabled && !derived_data_directory_usable(options))
                {
                core::log_path(core::LogLevel::Warning, "settings", "Derived data cache location is unavailable", options . directory);
                }
            set_derived_data_options(std::move(options));
            }
        catch (const std::exception & error)
            {
            core::log_format(core::LogLevel::Warning, "settings", "Could not configure the derived data cache: {}", error . what());
            set_derived_data_options({.directory = {}, .enabled = false});
            }
        }
    } // namespace tajs::assets
