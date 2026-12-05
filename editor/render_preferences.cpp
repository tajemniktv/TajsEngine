#include "editor/render_preferences.h"

#include <windows.h>

#include <atomic>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <format>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

namespace tajs::editor {
namespace {

std::string_view trim(std::string_view value) {
    constexpr std::string_view whitespace = " \t\r\n";
    const auto first = value.find_first_not_of(whitespace);
    if (first == std::string_view::npos) {
        return {};
    }
    return value.substr(first, value.find_last_not_of(whitespace) - first + 1);
}

void read_boolean(std::string_view value, bool &result) {
    if (value == "true" || value == "1") {
        result = true;
    } else if (value == "false" || value == "0") {
        result = false;
    }
}

void read_camera_speed(std::string_view value, float &speed) {
    if (value.empty()) {
        return;
    }
    float number;
    const auto end = value.data() + value.size();
    const auto [position, error] = std::from_chars(value.data(), end, number);
    if (error == std::errc{} && position == end && std::isfinite(number) && number > 0) {
        speed = number;
    }
}

void read_layout_size(std::string_view value, int &size) {
    if (value.empty()) {
        return;
    }
    int pixels = 0;
    const auto end = value.data() + value.size();
    const auto [position, error] = std::from_chars(value.data(), end, pixels);
    if (error == std::errc{} && position == end && pixels >= 100 && pixels <= 4096) {
        size = pixels;
    }
}

std::optional<DockSide> read_dock_side(std::string_view value, bool allow_bottom = false) {
    if (value == "left") {
        return DockSide::Left;
    }
    if (value == "right") {
        return DockSide::Right;
    }
    if (allow_bottom && value == "bottom") {
        return DockSide::Bottom;
    }
    return std::nullopt;
}

void read_dock_panel(std::string_view value, DockPanel &panel) {
    if (value == "outliner") {
        panel = DockPanel::Outliner;
    } else if (value == "details") {
        panel = DockPanel::Details;
    } else if (value == "content") {
        panel = DockPanel::Content;
    }
}

std::string_view dock_side_name(DockSide side) {
    switch (side) {
        case DockSide::Left: return "left";
        case DockSide::Right: return "right";
        case DockSide::Bottom: return "bottom";
    }
    return "left";
}

std::string_view dock_panel_name(DockPanel panel) {
    switch (panel) {
        case DockPanel::Outliner: return "outliner";
        case DockPanel::Details: return "details";
        case DockPanel::Content: return "content";
    }
    return "outliner";
}

[[noreturn]] void throw_file_error(const char *operation, const std::filesystem::path &path, DWORD error) {
    throw std::filesystem::filesystem_error(operation, path,
                                           std::error_code(static_cast<int>(error), std::system_category()));
}

std::filesystem::path local_app_data() {
    const DWORD capacity = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
    if (capacity == 0) {
        throw std::runtime_error("LOCALAPPDATA is unavailable for editor preferences.");
    }

    std::wstring app_data(capacity, L'\0');
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", app_data.data(), capacity);
    if (length == 0 || length >= capacity) {
        throw std::runtime_error("Could not read LOCALAPPDATA for editor preferences.");
    }
    app_data.resize(length);
    return std::filesystem::path(app_data);
}

bool store_editor_preferences(const std::filesystem::path &path, const EditorPreferences &preferences, bool replace);

} // namespace

std::filesystem::path editor_preferences_path() {
    return local_app_data() / L"Programs" / L"TajemnikTV" / L"TajsEngine" / L"settings.ini";
}

EditorPreferences load_or_migrate_editor_preferences() {
    const auto path = editor_preferences_path();
    const auto legacy = local_app_data() / L"TajemnikTV" / L"TajsEngine" / L"settings.ini";
    if (!std::filesystem::exists(path) && std::filesystem::exists(legacy)) {
        auto preferences = load_editor_preferences(legacy);
        if (store_editor_preferences(path, preferences, false)) {
            return preferences;
        }
    }
    return load_editor_preferences(path);
}

EditorPreferences load_editor_preferences(const std::filesystem::path &path) {
    if (path.empty()) {
        throw std::invalid_argument("The editor preferences path is empty.");
    }
    EditorPreferences preferences;
    std::ifstream source(path, std::ios::binary);
    if (!source) {
        const std::error_code open_error(errno, std::generic_category());
        std::error_code status_error;
        const bool exists = std::filesystem::exists(path, status_error);
        if (status_error) {
            throw std::filesystem::filesystem_error("Find editor preferences", path, status_error);
        }
        if (!exists) {
            return preferences;
        }
        throw std::filesystem::filesystem_error("Open editor preferences", path,
            open_error ? open_error : std::make_error_code(std::errc::io_error));
    }

    auto &workspace = preferences.workspace;
    bool swap_sides = false;
    int outliner_width = workspace.left_dock_width;
    int details_width = workspace.right_dock_width;
    int left_dock_width = 0;
    int right_dock_width = 0;
    std::optional<DockSide> outliner_dock;
    std::optional<DockSide> details_dock;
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
            const auto key = trim(entry.substr(0, separator));
            const auto value = trim(entry.substr(separator + 1));
            if (key == "gpu_timings") {
                read_boolean(value, preferences.gpu_timings);
            } else if (key == "always_meters") {
                read_boolean(value, preferences.always_meters);
            } else if (key == "camera_speed_mps") {
                read_camera_speed(value, preferences.camera_speed_mps);
            } else if (key == "realtime_viewport") {
                read_boolean(value, preferences.realtime_viewport);
            } else if (key == "vsync") {
                read_boolean(value, preferences.vsync);
            } else if (key == "outliner_width") {
                read_layout_size(value, outliner_width);
            } else if (key == "details_width") {
                read_layout_size(value, details_width);
            } else if (key == "left_dock_width") {
                read_layout_size(value, left_dock_width);
            } else if (key == "right_dock_width") {
                read_layout_size(value, right_dock_width);
            } else if (key == "assets_height") {
                read_layout_size(value, preferences.workspace.assets_height);
            } else if (key == "output_log_height") {
                read_layout_size(value, preferences.workspace.output_log_height);
            } else if (key == "outliner_visible") {
                read_boolean(value, preferences.workspace.outliner_visible);
            } else if (key == "details_visible") {
                read_boolean(value, preferences.workspace.details_visible);
            } else if (key == "assets_visible") {
                read_boolean(value, preferences.workspace.assets_visible);
            } else if (key == "output_log_visible") {
                read_boolean(value, preferences.workspace.output_log_visible);
            } else if (key == "swap_sides") {
                read_boolean(value, swap_sides);
            } else if (key == "outliner_dock") {
                if (const auto side = read_dock_side(value)) {
                    outliner_dock = side;
                }
            } else if (key == "details_dock") {
                if (const auto side = read_dock_side(value)) {
                    details_dock = side;
                }
            } else if (key == "content_dock") {
                workspace.content_dock = read_dock_side(value, true).value_or(workspace.content_dock);
            } else if (key == "left_dock_tab") {
                read_dock_panel(value, workspace.left_dock_tab);
            } else if (key == "right_dock_tab") {
                read_dock_panel(value, workspace.right_dock_tab);
            } else if (key == "scene_settings_tab") {
                read_boolean(value, preferences.workspace.scene_settings);
            } else if (key == "frame_limit" && !value.empty()) {
                unsigned limit = 0;
                const auto end = value.data() + value.size();
                const auto [position, error] = std::from_chars(value.data(), end, limit);
                if (error == std::errc{} && position == end && limit <= EditorPreferences::max_frame_limit) {
                    preferences.frame_limit = limit;
                }
            }
        }
    }
    workspace.left_dock_width = left_dock_width ? left_dock_width : swap_sides ? details_width : outliner_width;
    workspace.right_dock_width = right_dock_width ? right_dock_width : swap_sides ? outliner_width : details_width;
    workspace.outliner_dock = outliner_dock.value_or(swap_sides ? DockSide::Right : DockSide::Left);
    workspace.details_dock = details_dock.value_or(swap_sides ? DockSide::Left : DockSide::Right);
    if (workspace.output_log_visible && workspace.content_dock == DockSide::Bottom) {
        workspace.assets_visible = false;
    }
    if (source.bad() || !source.eof()) {
        throw std::filesystem::filesystem_error("Read editor preferences", path,
                                               std::make_error_code(std::errc::io_error));
    }
    return preferences;
}

namespace {

bool store_editor_preferences(const std::filesystem::path &path, const EditorPreferences &preferences, bool replace) {
    if (path.empty()) {
        throw std::invalid_argument("The editor preferences path is empty.");
    }
    auto contents = std::format("# TajsEngine editor preferences\ngpu_timings={}\nalways_meters={}\n",
                                preferences.gpu_timings, preferences.always_meters);
    contents += std::format("realtime_viewport={}\nvsync={}\nframe_limit={}\n",
                            preferences.realtime_viewport, preferences.vsync, preferences.frame_limit);
    if (preferences.camera_speed_mps != EditorPreferences::default_camera_speed_mps) {
        contents += std::format("camera_speed_mps={:.9g}\n", preferences.camera_speed_mps);
    }
    const auto &workspace = preferences.workspace;
    contents += std::format("left_dock_width={}\nright_dock_width={}\nassets_height={}\noutput_log_height={}\n"
                            "outliner_visible={}\ndetails_visible={}\nassets_visible={}\noutput_log_visible={}\n"
                            "outliner_dock={}\ndetails_dock={}\ncontent_dock={}\nleft_dock_tab={}\nright_dock_tab={}\n"
                            "scene_settings_tab={}\n",
                            workspace.left_dock_width, workspace.right_dock_width, workspace.assets_height, workspace.output_log_height,
                            workspace.outliner_visible, workspace.details_visible, workspace.assets_visible, workspace.output_log_visible,
                            dock_side_name(workspace.outliner_dock), dock_side_name(workspace.details_dock),
                            dock_side_name(workspace.content_dock), dock_panel_name(workspace.left_dock_tab),
                            dock_panel_name(workspace.right_dock_tab), workspace.scene_settings);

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
            throw_file_error("Create temporary editor preferences", temporary, error);
        }
    }
    if (file == INVALID_HANDLE_VALUE) {
        throw_file_error("Create unique temporary editor preferences", temporary, ERROR_FILE_EXISTS);
    }

    try {
        const auto length = static_cast<DWORD>(contents.size());
        DWORD written = 0;
        if (!WriteFile(file, contents.data(), length, &written, nullptr)) {
            throw_file_error("Write temporary editor preferences", temporary, GetLastError());
        }
        if (written != length) {
            throw_file_error("Write complete editor preferences", temporary, ERROR_WRITE_FAULT);
        }
        if (!FlushFileBuffers(file)) {
            throw_file_error("Flush temporary editor preferences", temporary, GetLastError());
        }
        const BOOL closed = CloseHandle(file);
        file = INVALID_HANDLE_VALUE;
        if (!closed) {
            throw_file_error("Close temporary editor preferences", temporary, GetLastError());
        }
        const DWORD move_flags = MOVEFILE_WRITE_THROUGH | (replace ? MOVEFILE_REPLACE_EXISTING : 0);
        if (!MoveFileExW(temporary.c_str(), path.c_str(), move_flags)) {
            const DWORD error = GetLastError();
            if (!replace && (error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS)) {
                std::error_code ignored;
                std::filesystem::remove(temporary, ignored);
                return false;
            }
            throw_file_error("Publish editor preferences", path, error);
        }
    } catch (...) {
        if (file != INVALID_HANDLE_VALUE) {
            CloseHandle(file);
        }
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        throw;
    }
    return true;
}

} // namespace

void save_editor_preferences(const std::filesystem::path &path, const EditorPreferences &preferences) {
    store_editor_preferences(path, preferences, true);
}

} // namespace tajs::editor
