#include "editor/render_preferences.h"

#include <windows.h>

#include <atomic>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

namespace tajs::editor {
namespace {

constexpr unsigned max_shadow_technique = 3;
constexpr float min_exposure_ev = -4.0f;
constexpr float max_exposure_ev = 4.0f;

bool valid_exposure(float value) {
    return std::isfinite(value) && value >= min_exposure_ev && value <= max_exposure_ev;
}

std::string_view trim(std::string_view value) {
    constexpr std::string_view whitespace = " \t\r\n";
    const auto first = value.find_first_not_of(whitespace);
    if (first == std::string_view::npos) {
        return {};
    }
    return value.substr(first, value.find_last_not_of(whitespace) - first + 1);
}

template<typename Number>
bool parse_number(std::string_view value, Number &result) {
    if (value.starts_with('+')) {
        value.remove_prefix(1);
        if (value.starts_with('-')) {
            return false;
        }
    }
    if (value.empty()) {
        return false;
    }
    const auto end = value.data() + value.size();
    const auto parsed = std::from_chars(value.data(), end, result);
    return parsed.ec == std::errc{} && parsed.ptr == end;
}

void read_boolean(std::string_view value, bool &result) {
    if (value == "true" || value == "1") {
        result = true;
    } else if (value == "false" || value == "0") {
        result = false;
    }
}

void read_entry(std::string_view key, std::string_view value, RenderPreferences &preferences) {
    if (key == "shadow_technique") {
        unsigned technique = 0;
        if (parse_number(value, technique) && technique <= max_shadow_technique) {
            preferences.shadow_technique = technique;
        }
    } else if (key == "ambient_occlusion") {
        read_boolean(value, preferences.ambient_occlusion);
    } else if (key == "screen_reflections") {
        read_boolean(value, preferences.screen_reflections);
    } else if (key == "exposure_ev") {
        float exposure = 0.0f;
        if (parse_number(value, exposure) && valid_exposure(exposure)) {
            preferences.exposure_ev = exposure;
        }
    } else if (key == "gpu_timings") {
        read_boolean(value, preferences.gpu_timings);
    }
}

[[noreturn]] void throw_file_error(const char *operation, const std::filesystem::path &path, DWORD error) {
    throw std::filesystem::filesystem_error(operation, path,
                                           std::error_code(static_cast<int>(error), std::system_category()));
}

} // namespace

std::filesystem::path render_preferences_path() {
    const DWORD capacity = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
    if (capacity == 0) {
        throw std::runtime_error("LOCALAPPDATA is unavailable for render preferences.");
    }

    std::wstring app_data(capacity, L'\0');
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", app_data.data(), capacity);
    if (length == 0 || length >= capacity) {
        throw std::runtime_error("Could not read LOCALAPPDATA for render preferences.");
    }
    app_data.resize(length);
    return std::filesystem::path(app_data) / L"TajemnikTV" / L"TajsEngine" / L"settings.ini";
}

RenderPreferences load_render_preferences(const std::filesystem::path &path) {
    if (path.empty()) {
        throw std::invalid_argument("The render preferences path is empty.");
    }
    RenderPreferences preferences;
    std::ifstream source(path, std::ios::binary);
    if (!source) {
        const std::error_code open_error(errno, std::generic_category());
        std::error_code status_error;
        const bool exists = std::filesystem::exists(path, status_error);
        if (status_error) {
            throw std::filesystem::filesystem_error("Find render preferences", path, status_error);
        }
        if (!exists) {
            return preferences;
        }
        throw std::filesystem::filesystem_error("Open render preferences", path,
            open_error ? open_error : std::make_error_code(std::errc::io_error));
    }

    std::string line;
    bool first_line = true;
    while (std::getline(source, line)) {
        std::string_view entry = line;
        if (first_line && entry.starts_with("\xEF\xBB\xBF")) {
            entry.remove_prefix(3);
        }
        first_line = false;
        entry = entry.substr(0, entry.find_first_of("#;"));
        const auto separator = entry.find('=');
        if (separator != std::string_view::npos) {
            read_entry(trim(entry.substr(0, separator)), trim(entry.substr(separator + 1)), preferences);
        }
    }
    if (source.bad() || !source.eof()) {
        throw std::filesystem::filesystem_error("Read render preferences", path,
                                               std::make_error_code(std::errc::io_error));
    }
    return preferences;
}

void save_render_preferences(const std::filesystem::path &path, const RenderPreferences &preferences) {
    if (path.empty()) {
        throw std::invalid_argument("The render preferences path is empty.");
    }
    if (preferences.shadow_technique > max_shadow_technique || !valid_exposure(preferences.exposure_ev)) {
        throw std::invalid_argument("Invalid render preferences.");
    }

    std::ostringstream output;
    output.imbue(std::locale::classic());
    output << std::boolalpha << std::setprecision(std::numeric_limits<float>::max_digits10)
           << "# TajsEngine render preferences\n"
           << "shadow_technique=" << preferences.shadow_technique << '\n'
           << "ambient_occlusion=" << preferences.ambient_occlusion << '\n'
           << "screen_reflections=" << preferences.screen_reflections << '\n'
           << "exposure_ev=" << preferences.exposure_ev << '\n'
           << "gpu_timings=" << preferences.gpu_timings << '\n';
    const auto contents = output.str();

    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path());
    }

    static std::atomic<std::uint64_t> temp_sequence{0};
    std::filesystem::path temporary;
    HANDLE file = INVALID_HANDLE_VALUE;
    for (unsigned attempt = 0; attempt < 16; ++attempt) {
        temporary = path;
        temporary += L"." + std::to_wstring(GetCurrentProcessId()) + L"." +
                     std::to_wstring(temp_sequence.fetch_add(1, std::memory_order_relaxed)) + L".tmp";
        file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            break;
        }
        const DWORD error = GetLastError();
        if (error != ERROR_FILE_EXISTS && error != ERROR_ALREADY_EXISTS) {
            throw_file_error("Create temporary render preferences", temporary, error);
        }
    }
    if (file == INVALID_HANDLE_VALUE) {
        throw_file_error("Create unique temporary render preferences", temporary, ERROR_FILE_EXISTS);
    }

    try {
        const auto length = static_cast<DWORD>(contents.size());
        DWORD written = 0;
        if (!WriteFile(file, contents.data(), length, &written, nullptr)) {
            throw_file_error("Write temporary render preferences", temporary, GetLastError());
        }
        if (written != length) {
            throw_file_error("Write complete render preferences", temporary, ERROR_WRITE_FAULT);
        }
        if (!FlushFileBuffers(file)) {
            throw_file_error("Flush temporary render preferences", temporary, GetLastError());
        }
        const BOOL closed = CloseHandle(file);
        file = INVALID_HANDLE_VALUE;
        if (!closed) {
            throw_file_error("Close temporary render preferences", temporary, GetLastError());
        }
        if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            throw_file_error("Replace render preferences", path, GetLastError());
        }
    } catch (...) {
        if (file != INVALID_HANDLE_VALUE) {
            CloseHandle(file);
        }
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        throw;
    }
}

} // namespace tajs::editor
