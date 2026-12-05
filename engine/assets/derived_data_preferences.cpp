#include "engine/assets/derived_data_preferences.h"

#include "engine/core/log.h"
#include "engine/platform/atomic_file.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <stdexcept>

namespace tajs::assets {
namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;

void validate(const DerivedDataPreferences &preferences) {
    const auto &path = preferences.directory;
    if (!path.empty() && (!path.is_absolute() || std::ranges::any_of(path.native(), [](wchar_t c) { return c < 32; }))) {
        throw std::invalid_argument("The configured cache directory must be an absolute directory path.");
    }
    if (!preferences.budget_bytes) throw std::invalid_argument("The cache budget must be positive.");
}

} // namespace

fs::path derived_data_preferences_path() {
    const auto directory = default_local_derived_data_directory();
    if (directory.empty()) throw std::runtime_error("LOCALAPPDATA is unavailable for engine preferences.");
    return directory.parent_path() / L"engine-preferences.json";
}

LoadedDerivedDataPreferences load_derived_data_preferences(const fs::path &path) {
    try {
        const auto source = path.empty() ? derived_data_preferences_path() : path;
        if (!fs::exists(source)) return {};
        std::ifstream input(source, std::ios::binary);
        if (!input) throw std::runtime_error("The engine preferences file could not be opened.");
        const auto document = Json::parse(input);
        if (document.at("schema_version") != 1) throw std::runtime_error("Unsupported engine preferences schema.");
        const auto &cache = document.at("derived_data");
        if (!cache.at("budget_bytes").is_number_unsigned()) {
            throw std::runtime_error("The cache budget must be a positive integer in bytes.");
        }
        const auto directory = cache.at("directory").get<std::string>();
        DerivedDataPreferences preferences{
            fs::path(std::u8string(directory.begin(), directory.end())),
            cache.at("budget_bytes").get<std::uint64_t>(),
            cache.at("enabled").get<bool>()
        };
        validate(preferences);
        return {std::move(preferences), {}};
    } catch (const std::exception &error) {
        return {{}, error.what()};
    }
}

void save_derived_data_preferences(const DerivedDataPreferences &preferences, const fs::path &path) {
    validate(preferences);
    const auto destination = path.empty() ? derived_data_preferences_path() : path;
    const auto directory = preferences.directory.generic_u8string();
    const Json document{
        {"schema_version", 1},
        {"derived_data", {
            {"enabled", preferences.enabled},
            {"directory", std::string(directory.begin(), directory.end())},
            {"budget_bytes", preferences.budget_bytes}
        }}
    };
    if (destination.has_parent_path()) fs::create_directories(destination.parent_path());
    platform::write_atomic_file(destination, [&](std::ostream &output) { output << document.dump(2) << '\n'; });
}

DerivedDataOptions effective_derived_data_options(const DerivedDataPreferences &preferences) {
    validate(preferences);
    auto directory = derived_data_directory_override().value_or(
        preferences.directory.empty() ? default_local_derived_data_directory() : preferences.directory);
    const bool enabled = preferences.enabled && !directory.empty();
    if (!directory.empty()) directory = fs::absolute(directory).lexically_normal().make_preferred();
    return {std::move(directory), preferences.budget_bytes, enabled};
}

void initialize_derived_data_preferences() {
    const auto loaded = load_derived_data_preferences();
    if (!loaded.diagnostic.empty()) {
        core::log_format(core::LogLevel::Warning, "settings", "Using default engine preferences: {}", loaded.diagnostic);
    }
    try {
        auto options = effective_derived_data_options(loaded.preferences);
        if (options.enabled && !derived_data_directory_usable(options)) {
            core::log_path(core::LogLevel::Warning, "settings", "Derived data cache location is unavailable", options.directory);
        }
        set_derived_data_options(std::move(options));
    } catch (const std::exception &error) {
        core::log_format(core::LogLevel::Warning, "settings", "Could not configure the derived data cache: {}", error.what());
        set_derived_data_options({.directory = {}, .enabled = false});
    }
}

} // namespace tajs::assets
