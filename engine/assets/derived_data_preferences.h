#pragma once

#include "engine/assets/derived_data.h"

#include <string>

namespace tajs::assets {

struct DerivedDataPreferences {
    // Empty uses the platform default directory.
    std::filesystem::path directory;
    std::uint64_t budget_bytes = default_derived_data_budget;
    bool enabled = true;
};

struct LoadedDerivedDataPreferences {
    DerivedDataPreferences preferences;
    std::string diagnostic;
};

std::filesystem::path derived_data_preferences_path();
LoadedDerivedDataPreferences load_derived_data_preferences(const std::filesystem::path &path = {});
void save_derived_data_preferences(const DerivedDataPreferences &preferences, const std::filesystem::path &path = {});
DerivedDataOptions effective_derived_data_options(const DerivedDataPreferences &preferences);
void initialize_derived_data_preferences();

} // namespace tajs::assets
