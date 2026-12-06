#pragma once

#include "engine/assets/derived_data.h"
#include "engine/core/settings.h"

#include <array>
#include <string>

namespace tajs::assets
    {
    struct DerivedDataPreferences
        {
        // Empty uses the platform default directory.
        std::filesystem::path directory;
        std::uint64_t         budget_bytes = default_derived_data_budget;
        bool                  enabled      = true;

        bool operator==(DerivedDataPreferences const &) const = default;
        };

    struct DerivedDataSetting : core::SettingDefinition
        {
        std::variant <std::filesystem::path DerivedDataPreferences::*, std::uint64_t DerivedDataPreferences::*,
                      bool DerivedDataPreferences::*> member;
        };

    struct LoadedDerivedDataPreferences
        {
        DerivedDataPreferences preferences;
        std::string            diagnostic;
        };

    std::filesystem::path derived_data_preferences_path();
    std::array <DerivedDataSetting, 3> const & derived_data_setting_schema();
    core::SettingValue derived_data_setting_value(DerivedDataPreferences const & preferences, DerivedDataSetting const & setting);
    void set_derived_data_setting(
            DerivedDataPreferences &           preferences,
            DerivedDataSetting const &         setting,
            std::optional <core::SettingValue> const & value
            );
    LoadedDerivedDataPreferences load_derived_data_preferences(std::filesystem::path const & path = {});
    void save_derived_data_preferences(DerivedDataPreferences const & preferences, std::filesystem::path const & path = {});
    DerivedDataOptions effective_derived_data_options(DerivedDataPreferences const & preferences);
    void initialize_derived_data_preferences();
    } // namespace tajs::assets
