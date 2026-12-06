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
        std::array <DerivedDataSetting, 3U> const settings{
                {
                {
                {
                .key = "derived_data.enabled",
                .label = "Enable cache",
                .description = "Stores regenerable derived products on disk when enabled.",
                .scopes = engine_scope,
                .default_value = DerivedDataPreferences{} . enabled
                },
                &DerivedDataPreferences::enabled
                },
                {
                {
                .key = "derived_data.directory",
                .label = "Cache location",
                .description = "An empty value uses the default local cache directory. TAJSENGINE_DERIVED_DATA overrides the preference.",
                .scopes = core::SettingScope::Engine | core::SettingScope::Session,
                .default_value = fs::path{},
                .unit = {},
                .constraint = core::SettingPathRule::AbsoluteOrEmpty
                },
                &DerivedDataPreferences::directory
                },
                {
                {
                .key = "derived_data.budget_bytes",
                .label = "Disk budget",
                .description = "Evicts the least recently used derived products over this limit.",
                .scopes = engine_scope,
                .default_value = DerivedDataPreferences{} . budget_bytes,
                .unit = "bytes",
                .constraint = core::SettingRange{.minimum = 1.0L}
                },
                &DerivedDataPreferences::budget_bytes
                }
                }
                };

        std::string_view json_key(DerivedDataSetting const & setting)
            {
            constexpr std::string_view prefix = "derived_data.";
            return setting . key . substr(prefix . size());
            }

        void validate(DerivedDataPreferences const & preferences)
            {
            for (auto const & setting : settings)
                {
                core::validate_setting_value(setting, derived_data_setting_value(preferences, setting));
                }
            }
        } // namespace

    std::array <DerivedDataSetting, 3U> const & derived_data_setting_schema() { return settings; }

    core::SettingValue derived_data_setting_value(DerivedDataPreferences const & preferences, DerivedDataSetting const & setting)
        {
        return std::visit([&](auto member) -> core::SettingValue { return preferences .* member; }, setting . member);
        }

    void set_derived_data_setting(
            DerivedDataPreferences &           preferences,
            DerivedDataSetting const &         setting,
            std::optional <core::SettingValue> const & value
            )
        {
        auto const & candidate = value ? *value : setting . default_value;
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
        auto const directory = default_local_derived_data_directory();
        if (directory . empty())
            {
            throw std::runtime_error("LOCALAPPDATA is unavailable for engine preferences.");
            }
        return directory . parent_path() / L"engine-preferences.json";
        }

    LoadedDerivedDataPreferences load_derived_data_preferences(fs::path const & path)
        {
        try
            {
            auto const source = path . empty() ? derived_data_preferences_path() : path;
            if (!fs::exists(source))
                {
                return {};
                }
            std::ifstream input(source, std::ios::binary);
            if (input . fail())
                {
                throw std::runtime_error("The engine preferences file could not be opened.");
                }
            auto const document = Json::parse(input);
            if (document . at("schema_version") != 1)
                {
                throw std::runtime_error("Unsupported engine preferences schema.");
                }
            auto const & cache = document . at("derived_data");
            if (!cache . is_object())
                {
                throw std::runtime_error("The cache settings must be an object.");
                }
            DerivedDataPreferences preferences;
            for (auto const & setting : settings)
                {
                auto const entry = cache . find(json_key(setting));
                if (entry == cache . end())
                    {
                    continue;
                    }
                auto const value = std::visit(
                                              [&]<class Field>(Field const &) -> core::SettingValue
                                                  {
                                                  if constexpr (std::is_same_v <Field, fs::path>)
                                                      {
                                                      return core::parse_setting_value(setting, entry -> get <std::string>());
                                                      }
                                                  else if constexpr (std::is_same_v <Field, std::uint64_t>)
                                                      {
                                                      if (!entry -> is_number_unsigned())
                                                          {
                                                          throw std::runtime_error(
                                                                                   "The cache budget must be an unsigned integer in bytes."
                                                                                  );
                                                          }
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
            return {.preferences = std::move(preferences), .diagnostic = {}};
            }
        catch (std::exception const & error)
            {
            return {.preferences = {}, .diagnostic = error . what()};
            }
        }

    void save_derived_data_preferences(DerivedDataPreferences const & preferences, fs::path const & path)
        {
        validate(preferences);
        auto const destination = path . empty() ? derived_data_preferences_path() : path;
        Json       cache       = Json::object();
        for (auto const & setting : settings)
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
        Json const document{{"schema_version", 1}, {"derived_data", std::move(cache)}};
        if (destination . has_parent_path())
            {
            static_cast <void>(fs::create_directories(destination . parent_path()));
            }
        platform::write_atomic_file(destination, [&](std::ostream & output) { output << document . dump(2) << '\n'; });
        }

    DerivedDataOptions effective_derived_data_options(DerivedDataPreferences const & preferences)
        {
        validate(preferences);
        auto directory = derived_data_directory_override() . value_or(
                                                                      preferences . directory . empty() ?
                                                                          default_local_derived_data_directory() :
                                                                          preferences . directory
                                                                     );
        bool const enabled = preferences . enabled && !directory . empty();
        if (!directory . empty())
            {
            directory = fs::absolute(directory) . lexically_normal() . make_preferred();
            }
        return {.directory = std::move(directory), .budget_bytes = preferences . budget_bytes, .enabled = enabled};
        }

    void initialize_derived_data_preferences()
        {
        auto const loaded = load_derived_data_preferences();
        if (!loaded . diagnostic . empty())
            {
            core::log_format(core::LogLevel::Warning, "settings", "Using default engine preferences: {}", loaded . diagnostic);
            }
        try
            {
            auto const options = effective_derived_data_options(loaded . preferences);
            if (options . enabled && !derived_data_directory_usable(options))
                {
                core::log_path(core::LogLevel::Warning, "settings", "Derived data cache location is unavailable", options . directory);
                }
            set_derived_data_options(options);
            }
        catch (std::exception const & error)
            {
            core::log_format(core::LogLevel::Warning, "settings", "Could not configure the derived data cache: {}", error . what());
            set_derived_data_options({.directory = {}, .enabled = false});
            }
        }
    } // namespace tajs::assets
