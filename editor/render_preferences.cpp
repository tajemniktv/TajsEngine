#include "editor/render_preferences.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <format>
#include <fstream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>

namespace tajs::editor
    {
    namespace
        {
        std::string_view trim(std::string_view const value)
            {
            constexpr std::string_view whitespace = " \t\r\n";
            auto const                 first      = value . find_first_not_of(whitespace);
            if (first == std::string_view::npos)
                {
                return {};
                }
            return value . substr(first, value . find_last_not_of(whitespace) - first + 1ULL);
            }

        void read_boolean(std::string_view const value, bool & result)
            {
            if (value == "true" || value == "1")
                {
                result = true;
                }
            else if (value == "false" || value == "0")
                {
                result = false;
                }
            }

        void read_layout_size(std::string_view const value, int & size)
            {
            if (value . empty())
                {
                return;
                }
            int        pixels            = 0;
            auto const end               = value . data() + value . size();
            if (auto const parsed = std::from_chars(value . data(), end, pixels);
                parsed . ec == std::errc{} && parsed . ptr == end && pixels >= 100 && pixels <= 4096)
                {
                size = pixels;
                }
            }

        constexpr std::array <std::string_view, 3> dock_sides{"left", "right", "bottom"};
        constexpr std::array <std::string_view, 3> dock_panels{"outliner", "details", "content"};
        constexpr core::SettingRange               layout_range{.minimum = 100.0L, .maximum = 4096};
        constexpr auto                             editor_scope = static_cast <core::SettingScopeMask>(core::SettingScope::Editor);
        using PreferenceConstraint                              = decltype(core::SettingDefinition::constraint);

        template <auto Member> decltype(auto) field(auto & preferences)
            {
            if constexpr (requires { preferences .* Member; })
                {
                return (preferences .* Member);
                }
            else
                {
                return (preferences . workspace .* Member);
                }
            }

        template <class Enum> constexpr auto enum_names()
            {
            if constexpr (std::is_same_v <Enum, DockSide>)
                {
                return dock_sides;
                }
            else
                {
                return dock_panels;
                }
            }

        template <auto Member> EditorSetting editor_setting(
                std::string_view const key,
                std::string_view const label,
                std::string_view const description,
                std::string_view     presentation_key = {},
                std::string_view const unit             = {},
                PreferenceConstraint constraint       = {}
                )
            {
            using Field    = std::remove_cvref_t <decltype(field <Member>(std::declval <EditorPreferences &>()))>;
            auto const get = [](EditorPreferences const & preferences) -> core::SettingValue
                {
                if constexpr (std::is_enum_v <Field>)
                    {
                    return std::string(enum_names <Field>() . at(static_cast <std::size_t>(field <Member>(preferences))));
                    }
                else
                    {
                    return field <Member>(preferences);
                    }
                };
            auto const set = [](EditorPreferences & preferences, core::SettingValue const & value)
                {
                if constexpr (std::is_enum_v <Field>)
                    {
                    constexpr auto names        = enum_names <Field>();
                    auto const     choice       = std::ranges::find(names, std::get <std::string>(value));
                    field <Member>(preferences) = static_cast <Field>(choice - names . begin());
                    }
                else
                    {
                    field <Member>(preferences) = std::get <Field>(value);
                    }
                };
            return {
                    {key, label, description, editor_scope, get(EditorPreferences{}), unit, constraint},
                    get,
                    set,
                    presentation_key
                    };
            }

        std::array const schema{
                editor_setting <&EditorPreferences::gpu_timings>(
                                                                 "gpu_timings",
                                                                 "Show GPU timings",
                                                                 "Shows GPU pass timing in the viewport and diagnostics.",
                                                                 "prefs.timings"
                                                                ),
                editor_setting <&EditorPreferences::always_meters>(
                                                                   "always_meters",
                                                                   "Always display distances in meters",
                                                                   "Keeps the same unit for small and large distances.",
                                                                   "prefs.meters"
                                                                  ),
                editor_setting <&EditorPreferences::realtime_viewport>(
                                                                       "realtime_viewport",
                                                                       "Real-time viewport",
                                                                       "Continues to render the viewport while idle.",
                                                                       "prefs.realtime"
                                                                      ),
                editor_setting <&EditorPreferences::vsync>(
                                                           "vsync",
                                                           "V-Sync",
                                                           "Synchronizes viewport presentation with the display.",
                                                           "prefs.vsync"
                                                          ),
                editor_setting <&EditorPreferences::frame_limit>(
                                                                 "frame_limit",
                                                                 "Viewport frame limit",
                                                                 "Limits viewport refresh. Zero is unlimited.",
                                                                 "prefs.cap",
                                                                 "fps",
                                                                 core::SettingRange{.minimum = 0.0L, .maximum = EditorPreferences::max_frame_limit}
                                                                ),
                editor_setting <&EditorPreferences::camera_speed_mps>(
                                                                      "camera_speed_mps",
                                                                      "Movement speed",
                                                                      "Sets the base speed of the editor fly camera.",
                                                                      "prefs.speed",
                                                                      "m/s",
                                                                      core::SettingRange{
                                                                              .minimum = 0.0L,
                                                                              .maximum = std::numeric_limits <float>::max(),
                                                                              .include_minimum = false
                                                                              }
                                                                     ),
                editor_setting <&WorkspacePreferences::left_dock_width>(
                                                                        "left_dock_width",
                                                                        "Left dock width",
                                                                        "Width of the left dock.",
                                                                        {},
                                                                        "DIP",
                                                                        layout_range
                                                                       ),
                editor_setting <&WorkspacePreferences::right_dock_width>(
                                                                         "right_dock_width",
                                                                         "Right dock width",
                                                                         "Width of the right dock.",
                                                                         {},
                                                                         "DIP",
                                                                         layout_range
                                                                        ),
                editor_setting <&WorkspacePreferences::assets_height>(
                                                                      "assets_height",
                                                                      "Content height",
                                                                      "Height of the content dock.",
                                                                      {},
                                                                      "DIP",
                                                                      layout_range
                                                                     ),
                editor_setting <&WorkspacePreferences::output_log_height>(
                                                                          "output_log_height",
                                                                          "Output log height",
                                                                          "Height of the output log.",
                                                                          {},
                                                                          "DIP",
                                                                          layout_range
                                                                         ),
                editor_setting <&WorkspacePreferences::outliner_visible>(
                                                                         "outliner_visible",
                                                                         "Outliner visibility",
                                                                         "Keeps the Outliner visible between editor sessions."
                                                                        ),
                editor_setting <&WorkspacePreferences::details_visible>(
                                                                        "details_visible",
                                                                        "Details visibility",
                                                                        "Keeps the Details panel visible between editor sessions."
                                                                       ),
                editor_setting <&WorkspacePreferences::assets_visible>(
                                                                       "assets_visible",
                                                                       "Content visibility",
                                                                       "Keeps the Content panel visible between editor sessions."
                                                                      ),
                editor_setting <&WorkspacePreferences::output_log_visible>(
                                                                           "output_log_visible",
                                                                           "Output Log visibility",
                                                                           "Keeps the Output Log visible between editor sessions."
                                                                          ),
                editor_setting <&WorkspacePreferences::outliner_dock>(
                                                                      "outliner_dock",
                                                                      "Outliner dock",
                                                                      "Dock containing the Outliner.",
                                                                      {},
                                                                      {},
                                                                      core::SettingChoices(dock_sides) . first(2ULL)
                                                                     ),
                editor_setting <&WorkspacePreferences::details_dock>(
                                                                     "details_dock",
                                                                     "Details dock",
                                                                     "Dock containing the Details panel.",
                                                                     {},
                                                                     {},
                                                                     core::SettingChoices(dock_sides) . first(2ULL)
                                                                    ),
                editor_setting <&WorkspacePreferences::content_dock>(
                                                                     "content_dock",
                                                                     "Content dock",
                                                                     "Dock containing the Content panel.",
                                                                     {},
                                                                     {},
                                                                     core::SettingChoices(dock_sides)
                                                                    ),
                editor_setting <&WorkspacePreferences::left_dock_tab>(
                                                                      "left_dock_tab",
                                                                      "Left active tab",
                                                                      "Active panel in the left dock.",
                                                                      {},
                                                                      {},
                                                                      core::SettingChoices(dock_panels)
                                                                     ),
                editor_setting <&WorkspacePreferences::right_dock_tab>(
                                                                       "right_dock_tab",
                                                                       "Right active tab",
                                                                       "Active panel in the right dock.",
                                                                       {},
                                                                       {},
                                                                       core::SettingChoices(dock_panels)
                                                                      ),
                editor_setting <&WorkspacePreferences::scene_settings>(
                                                                       "scene_settings_tab",
                                                                       "Level settings panel",
                                                                       "Opens Level settings in the Details dock."
                                                                      )
                };

        [[noreturn]] void throw_file_error(char const * operation, std::filesystem::path const & path, DWORD error)
            {
            throw std::filesystem::filesystem_error(
                                                    operation,
                                                    path,
                                                    std::error_code(static_cast <int>(error), std::system_category())
                                                   );
            }

        std::filesystem::path local_app_data()
            {
            DWORD const capacity = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0UL);
            if (capacity == 0UL)
                {
                throw std::runtime_error("LOCALAPPDATA is unavailable for editor preferences.");
                }

            std::wstring app_data(capacity, L'\0');
            DWORD const  length = GetEnvironmentVariableW(L"LOCALAPPDATA", app_data . data(), capacity);
            if (length == 0UL || length >= capacity)
                {
                throw std::runtime_error("Could not read LOCALAPPDATA for editor preferences.");
                }
            app_data . resize(length);
        return {app_data};
            }

        bool store_editor_preferences(std::filesystem::path const & path, EditorPreferences const & preferences, bool replace);
        } // namespace

    std::span <EditorSetting const> editor_setting_schema() { return schema; }

    void edit_editor_setting(
            EditorPreferences &              preferences,
            EditorSetting const &            setting,
            std::optional <std::string_view> value
            )
        {
        setting . set(preferences, value ? core::parse_setting_value(setting, *value) : setting . default_value);
        }

    std::filesystem::path editor_preferences_path()
        {
        return local_app_data() / L"Programs" / L"TajemnikTV" / L"TajsEngine" / L"settings.ini";
        }

    EditorPreferences load_or_migrate_editor_preferences()
        {
        auto const path = editor_preferences_path();
        if (!std::filesystem::exists(path))
            {
            auto const legacy = local_app_data() / L"TajemnikTV" / L"TajsEngine" / L"settings.ini";
            if (std::filesystem::exists(legacy))
                {
                if (auto preferences = load_editor_preferences(legacy); store_editor_preferences(path, preferences, false))
                    {
                    return preferences;
                    }
                }
            }
        return load_editor_preferences(path);
        }

    EditorPreferences load_editor_preferences(std::filesystem::path const & path)
        {
        if (path . empty())
            {
            throw std::invalid_argument("The editor preferences path is empty.");
            }
        EditorPreferences preferences;
        std::ifstream     source(path, std::ios::binary);
        if (!source)
            {
            std::error_code const open_error(errno, std::generic_category());
            std::error_code       status_error;
            bool const            exists = std::filesystem::exists(path, status_error);
            if (status_error)
                {
                throw std::filesystem::filesystem_error("Find editor preferences", path, status_error);
                }
            if (!exists)
                {
                return preferences;
                }
            throw std::filesystem::filesystem_error(
                                                    "Open editor preferences",
                                                    path,
                                                    open_error ? open_error : std::make_error_code(std::errc::io_error)
                                                   );
            }

        auto &      workspace            = preferences . workspace;
        bool        swap_sides           = false;
        int         outliner_width       = workspace . left_dock_width;
        int         details_width        = workspace . right_dock_width;
        bool        has_left_dock_width  = false;
        bool        has_right_dock_width = false;
        bool        has_outliner_dock    = false;
        bool        has_details_dock     = false;
        std::string line;
        bool        first_line = true;
        while (std::getline(source, line))
            {
            std::string_view entry = line;
            if (first_line && entry . starts_with("\xEF\xBB\xBF"))
                {
                entry . remove_prefix(3ULL);
                }
            first_line           = false;
            entry                = entry . substr(0ULL, entry . find_first_of("#;"));
            if (auto const separator = entry . find('='); separator != std::string_view::npos)
                {
                auto const key     = trim(entry . substr(0ULL, separator));
                auto const value   = trim(entry . substr(separator + 1ULL));
                if (auto const setting = std::ranges::find(schema, key, &EditorSetting::key); setting != schema . end())
                    {
                    auto input = value;
                    if (std::holds_alternative <bool>(setting -> default_value))
                        {
                        // Legacy editor files accepted numeric boolean flags.
                        if (input == "1")
                            {
                            input = "true";
                            }
                        if (input == "0")
                            {
                            input = "false";
                            }
                        }
                    try
                        {
                        edit_editor_setting(preferences, *setting, input);
                        has_left_dock_width  = has_left_dock_width || key == "left_dock_width";
                        has_right_dock_width = has_right_dock_width || key == "right_dock_width";
                        has_outliner_dock    = has_outliner_dock || key == "outliner_dock";
                        has_details_dock     = has_details_dock || key == "details_dock";
                        }
                    catch (std::invalid_argument const &)
                        {
                        // Old INI files can contain obsolete or malformed fields.
                        }
                    }
                else if (key == "outliner_width")
                    {
                    read_layout_size(value, outliner_width);
                    }
                else if (key == "details_width")
                    {
                    read_layout_size(value, details_width);
                    }
                else if (key == "swap_sides")
                    {
                    read_boolean(value, swap_sides);
                    }
                }
            }
        if (!has_left_dock_width)
            {
            workspace . left_dock_width = swap_sides ? details_width : outliner_width;
            }
        if (!has_right_dock_width)
            {
            workspace . right_dock_width = swap_sides ? outliner_width : details_width;
            }
        if (!has_outliner_dock)
            {
            workspace . outliner_dock = swap_sides ? DockSide::Right : DockSide::Left;
            }
        if (!has_details_dock)
            {
            workspace . details_dock = swap_sides ? DockSide::Left : DockSide::Right;
            }
        if (workspace . output_log_visible && workspace . content_dock == DockSide::Bottom)
            {
            workspace . assets_visible = false;
            }
        if (source . bad() || !source . eof())
            {
            throw std::filesystem::filesystem_error(
                                                    "Read editor preferences",
                                                    path,
                                                    std::make_error_code(std::errc::io_error)
                                                   );
            }
        return preferences;
        }

    namespace
        {
        bool store_editor_preferences(std::filesystem::path const & path, EditorPreferences const & preferences, bool const replace)
            {
            if (path . empty())
                {
                throw std::invalid_argument("The editor preferences path is empty.");
                }
            std::string contents = "# TajsEngine editor preferences\n";
            for (auto const & setting : schema)
                {
                auto const value = setting . get(preferences);
                core::validate_setting_value(setting, value);
                if (setting . key == "camera_speed_mps" && value == setting . default_value)
                    {
                    continue;
                    }
                contents += std::format("{}={}\n", setting . key, core::format_setting_value(value));
                }

            if (!std::in_range <DWORD>(contents . size()))
                {
                throw std::length_error("Editor preferences are too large to write.");
                }
            if (path . has_parent_path())
                {
                std::filesystem::create_directories(path . parent_path());
                }

            static std::atomic <std::uint64_t> temp_sequence{0ULL};
            std::filesystem::path              temporary;
            HANDLE                             file = INVALID_HANDLE_VALUE;
            for (unsigned attempt = 0U; attempt < 16U; ++attempt)
                {
                temporary = path;
                temporary += L"." + std::to_wstring(GetCurrentProcessId()) + L"." +
                        std::to_wstring(temp_sequence . fetch_add(1ULL, std::memory_order_relaxed)) + L".tmp";
                file = CreateFileW(temporary . c_str(), GENERIC_WRITE, 0UL, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (file != INVALID_HANDLE_VALUE)
                    {
                    break;
                    }
                DWORD const error = GetLastError();
                if (error != ERROR_FILE_EXISTS && error != ERROR_ALREADY_EXISTS)
                    {
                    throw_file_error("Create temporary editor preferences", temporary, error);
                    }
                }
            if (file == INVALID_HANDLE_VALUE)
                {
                throw_file_error("Create unique temporary editor preferences", temporary, ERROR_FILE_EXISTS);
                }

            try
                {
                auto const length  = static_cast <DWORD>(contents . size());
                DWORD      written = 0UL;
                if (!WriteFile(file, contents . data(), length, &written, nullptr))
                    {
                    throw_file_error("Write temporary editor preferences", temporary, GetLastError());
                    }
                if (written != length)
                    {
                    throw_file_error("Write complete editor preferences", temporary, ERROR_WRITE_FAULT);
                    }
                if (!FlushFileBuffers(file))
                    {
                    throw_file_error("Flush temporary editor preferences", temporary, GetLastError());
                    }
                BOOL const closed = CloseHandle(file);
                file              = INVALID_HANDLE_VALUE;
                if (!closed)
                    {
                    throw_file_error("Close temporary editor preferences", temporary, GetLastError());
                    }
                if (DWORD const move_flags = MOVEFILE_WRITE_THROUGH | (replace ? MOVEFILE_REPLACE_EXISTING : 0UL);
                    MoveFileExW(temporary . c_str(), path . c_str(), move_flags) == FALSE)
                    {
                    DWORD const error = GetLastError();
                    if (!replace && (error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS))
                        {
                        std::error_code ignored;
                        std::filesystem::remove(temporary, ignored);
                        return false;
                        }
                    throw_file_error("Publish editor preferences", path, error);
                    }
                }
            catch (...)
                {
                if (file != INVALID_HANDLE_VALUE)
                    {
                    CloseHandle(file);
                    }
                std::error_code ignored;
                std::filesystem::remove(temporary, ignored);
                throw;
                }
            return true;
            }
        } // namespace

    void save_editor_preferences(std::filesystem::path const & path, EditorPreferences const & preferences)
        {
        store_editor_preferences(path, preferences, true);
        }
    } // namespace tajs::editor
