#include "editor/render_preferences.h"
#include "editor/editor_shortcuts.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <cmath>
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

namespace tajs::editor {
namespace {
std::string_view trim(std::string_view const value) {
    constexpr std::string_view whitespace = " \t\r\n";
    auto const                 first = value.find_first_not_of(whitespace);
    if (first == std::string_view::npos) {
        return {};
    }
    return value.substr(first, value.find_last_not_of(whitespace) - first + 1ULL);
}

std::string_view strip_ini_comments(std::string_view const line) {
    bool in_quotes = false;
    bool escaped = false;
    for (std::size_t index = 0; index < line.size(); ++index) {
        char const ch = line[index];
        if (escaped) {
            escaped = false;
            continue;
        }
        if (in_quotes && ch == '\\') {
            escaped = true;
            continue;
        }
        if (ch == '"') {
            in_quotes = !in_quotes;
            continue;
        }
        if (!in_quotes && (ch == '#' || ch == ';')) {
            return line.substr(0ULL, index);
        }
    }
    return line;
}

std::optional<std::string> decode_ini_value(std::string_view const raw) {
    auto const trimmed = trim(raw);
    if (!trimmed.starts_with('"')) {
        return std::string(trimmed);
    }
    if (trimmed.size() < 2ULL) {
        return std::nullopt;
    }
    std::string out;
    out.reserve(trimmed.size() - 2ULL);
    bool escaped = false;
    for (std::size_t index = 1ULL; index < trimmed.size(); ++index) {
        char const ch = trimmed[index];
        if (escaped) {
            switch (ch) {
                case '"':
                    out.push_back('"');
                    break;
                case '\\':
                    out.push_back('\\');
                    break;
                case 'n':
                    out.push_back('\n');
                    break;
                case 'r':
                    out.push_back('\r');
                    break;
                case 't':
                    out.push_back('\t');
                    break;
                default:
                    return std::nullopt;
            }
            escaped = false;
            continue;
        }
        if (ch == '\\') {
            escaped = true;
            continue;
        }
        if (ch == '"') {
            if (!trim(trimmed.substr(index + 1ULL)).empty()) {
                return std::nullopt;
            }
            return out;
        }
        out.push_back(ch);
    }
    return std::nullopt;
}

std::string encode_ini_value(std::string const& text) {
    bool const needs_quotes =
        text.starts_with('"') ||
        (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.back() == ' ' || text.back() == '\t')) ||
        std::ranges::any_of(text, [](char const ch) {
            return ch == '#' || ch == ';' || ch == '"' || ch == '\\' || ch == '\r' || ch == '\n' || ch == '\t';
        });
    if (!needs_quotes) {
        return text;
    }
    std::string out;
    out.reserve(text.size() + 4ULL);
    out.push_back('"');
    for (char const ch : text) {
        switch (ch) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                out.push_back(ch);
                break;
        }
    }
    out.push_back('"');
    return out;
}

std::wstring utf8_to_wide_checked(std::string_view const text, std::string_view const field_label) {
    if (text.empty()) {
        return {};
    }
    if (text.size() > 256ULL || std::ranges::any_of(text, [](unsigned char const ch) { return ch < 0x20U || ch == 0x7FU; })) {
        throw std::invalid_argument(std::format("{} contains invalid characters.", field_label));
    }
    int const wide_len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (wide_len <= 0) {
        throw std::invalid_argument(std::format("{} must be valid UTF-8.", field_label));
    }
    std::wstring wide(static_cast<std::size_t>(wide_len), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), wide.data(), wide_len) != wide_len) {
        throw std::invalid_argument(std::format("{} must be valid UTF-8.", field_label));
    }
    return wide;
}

void validate_font_family_setting(core::SettingValue const& value) {
    auto const& text = std::get<std::string>(value);
    (void)utf8_to_wide_checked(text, "Font family");
}

void validate_ui_width_setting(core::SettingValue const& value) {
    auto const& text = std::get<std::string>(value);
    if (!valid_ui_width_setting(text)) {
        throw std::invalid_argument("Font width must be default or a number in the range 25 to 200.");
    }
}

void read_boolean(std::string_view const value, bool& result) {
    if (value == "true" || value == "1") {
        result = true;
    } else if (value == "false" || value == "0") {
        result = false;
    }
}

void read_layout_size(std::string_view const value, int& size) {
    if (value.empty()) {
        return;
    }
    int        pixels = 0;
    auto const end = value.data() + value.size();
    if (auto const parsed = std::from_chars(value.data(), end, pixels);
        parsed.ec == std::errc{} && parsed.ptr == end && pixels >= 100 && pixels <= 4096) {
        size = pixels;
    }
}

constexpr std::string_view binding_key_prefix = "keybind.";

void read_key_binding(KeyBindings& bindings, std::string_view id, std::string_view value) {
    auto const commands = editor_commands();
    auto const command = std::ranges::find(commands, id, &EditorCommand::id);
    auto const chord = parse_shortcut(value);
    if (command != commands.end() && (chord || value == "none")) {
        bindings.insert_or_assign(command->action, chord);
    }
}

void remove_conflicting_bindings(KeyBindings& bindings) {
    for (auto binding = bindings.begin(); binding != bindings.end();) {
        auto const& [action, chord] = *binding;
        if (chord && shortcut_conflict(action, *chord, bindings)) {
            bindings.erase(binding);
            // Erasing an override restores its default, which may conflict with an earlier action.
            binding = bindings.begin();
        } else {
            ++binding;
        }
    }
}

void append_key_bindings(std::string& contents, KeyBindings const& bindings) {
    for (auto const& [action, chord] : bindings) {
        auto const* command = command_descriptor(action);
        if (command && (!chord || (bindable_shortcut(*chord) && !shortcut_conflict(action, *chord, bindings)))) {
            contents += std::format("{}{}={}\n", binding_key_prefix, command->id, format_shortcut(chord));
        }
    }
}

constexpr std::array<std::string_view, 3> distance_unit_labels{"Meters (m)", "Centimeters (cm)", "Millimeters (mm)"};
constexpr std::array<std::string_view, 3> dock_sides{"left", "right", "bottom"};
constexpr std::array<std::string_view, 3> dock_side_labels{"Left", "Right", "Bottom"};
constexpr std::array<std::string_view, 5> dock_panels{"outliner", "details", "content", "output-log", "diagnostics"};
constexpr std::array<std::string_view, 5> dock_panel_labels{"Outliner", "Details", "Content", "Output Log", "Diagnostics"};
constexpr std::array<std::string_view, 3> ui_density_names{"compact", "standard", "comfortable"};
constexpr std::array<std::string_view, 3> ui_density_labels{"Compact", "Standard", "Comfortable"};
constexpr std::array<std::string_view, 3> ui_optical_mode_names{"default", "auto", "fixed"};
constexpr std::array<std::string_view, 3> ui_optical_mode_labels{"Default", "Auto", "Fixed"};
constexpr std::string_view                floating_panel_prefix = "floating.";
constexpr core::SettingRange              layout_range{.minimum = 100.0L, .maximum = 4096};
constexpr auto                            editor_scope = static_cast<core::SettingScopeMask>(core::SettingScope::Editor);
using PreferenceConstraint = decltype(core::SettingDefinition::constraint);

std::optional<core::Rect> read_floating_panel(std::string_view value) {
    std::array<float, 4> bounds{};
    for (std::size_t index = 0; index < bounds.size(); ++index) {
        auto const separator = value.find(',');
        auto const part = value.substr(0, separator);
        int        pixels = 0;
        auto const parsed = std::from_chars(part.data(), part.data() + part.size(), pixels);
        if (parsed.ec != std::errc{} || parsed.ptr != part.data() + part.size() || pixels < -1'000'000 || pixels > 1'000'000 ||
            (separator == std::string_view::npos) != (index + 1 == bounds.size())) {
            return std::nullopt;
        }
        bounds[index] = static_cast<float>(pixels);
        value.remove_prefix(part.size() + (separator == std::string_view::npos ? 0U : 1U));
    }
    core::Rect const rectangle{bounds[0], bounds[1], bounds[2], bounds[3]};
    return rectangle.empty() ? std::nullopt : std::optional{rectangle};
}

template <auto Member, graphics::MemorySubsystem Subsystem> decltype(auto) field(auto& preferences) {
    if constexpr (Subsystem != graphics::MemorySubsystem::Count) {
        return (preferences.gpu_memory_budgets[static_cast<std::size_t>(Subsystem)].*Member);
    } else if constexpr (requires { preferences.*Member; }) {
        return (preferences.*Member);
    } else {
        return (preferences.workspace.*Member);
    }
}

template <class Enum> constexpr auto enum_names() {
    if constexpr (std::is_same_v<Enum, DockSide>) {
        return dock_sides;
    } else if constexpr (std::is_same_v<Enum, DistanceUnit>) {
        return distance_unit_names;
    } else if constexpr (std::is_same_v<Enum, ui::Density>) {
        return ui_density_names;
    } else if constexpr (std::is_same_v<Enum, ui::OpticalMode>) {
        return ui_optical_mode_names;
    } else {
        return dock_panels;
    }
}

template <class Enum> constexpr core::SettingChoices enum_labels() {
    if constexpr (std::is_same_v<Enum, DockSide>) {
        return core::SettingChoices(dock_side_labels);
    } else if constexpr (std::is_same_v<Enum, DistanceUnit>) {
        return core::SettingChoices(distance_unit_labels);
    } else if constexpr (std::is_same_v<Enum, ui::Density>) {
        return core::SettingChoices(ui_density_labels);
    } else if constexpr (std::is_same_v<Enum, ui::OpticalMode>) {
        return core::SettingChoices(ui_optical_mode_labels);
    } else {
        return core::SettingChoices(dock_panel_labels);
    }
}

template <auto Member, graphics::MemorySubsystem Subsystem = graphics::MemorySubsystem::Count>
EditorSetting editor_setting(std::string_view const key, std::string_view const label, std::string_view const description,
                             std::string_view presentation_key = {}, std::string_view const unit = {}, PreferenceConstraint constraint = {},
                             void (*validate)(core::SettingValue const&) = nullptr) {
    using Field = std::remove_cvref_t<decltype(field<Member, Subsystem>(std::declval<EditorPreferences&>()))>;
    auto const get = [](EditorPreferences const& preferences) -> core::SettingValue {
        if constexpr (std::is_enum_v<Field>) {
            return std::string(enum_names<Field>().at(static_cast<std::size_t>(field<Member, Subsystem>(preferences))));
        } else {
            return field<Member, Subsystem>(preferences);
        }
    };
    auto const set = [](EditorPreferences& preferences, core::SettingValue const& value) {
        if constexpr (std::is_enum_v<Field>) {
            constexpr auto names = enum_names<Field>();
            auto const     choice = std::ranges::find(names, std::get<std::string>(value));
            field<Member, Subsystem>(preferences) = static_cast<Field>(choice - names.begin());
        } else if constexpr (std::is_same_v<Field, std::string>) {
            auto const& raw = std::get<std::string>(value);
            if constexpr (requires { preferences.ui_width; }) {
                if (&field<Member, Subsystem>(preferences) == &preferences.ui_width) {
                    field<Member, Subsystem>(preferences) = std::string(trim(raw));
                    return;
                }
            }
            field<Member, Subsystem>(preferences) = raw;
        } else {
            field<Member, Subsystem>(preferences) = std::get<Field>(value);
        }
    };
    core::SettingChoices labels{};
    if constexpr (std::is_enum_v<Field>) {
        labels = enum_labels<Field>();
    }
    return {
        {key, label, description, editor_scope, get(EditorPreferences{}), unit, constraint}, get, set, presentation_key, labels, validate};
}

#define TAJS_GPU_MEMORY_SETTINGS(subsystem, key, label)                                                                                 \
    editor_setting<&GpuMemoryBudgetPreference::soft_target_mib, graphics::MemorySubsystem::subsystem>(                                  \
        "gpu_memory." key ".soft_target_mib", label " soft target",                                                                     \
        "Protects unused GPU memory up to this target against lower priorities and equal-priority borrowing. Zero disables protection.",\
        "prefs.gpu_memory." key ".soft_target", "MiB"),                                                                                 \
    editor_setting<&GpuMemoryBudgetPreference::hard_ceiling_mib, graphics::MemorySubsystem::subsystem>(                                 \
        "gpu_memory." key ".hard_ceiling_mib", label " hard ceiling",                                                                   \
        "Caps new managed GPU memory allocations for this subsystem. Zero removes its ceiling.",                                        \
        "prefs.gpu_memory." key ".hard_ceiling", "MiB"),                                                                                \
    editor_setting<&GpuMemoryBudgetPreference::priority, graphics::MemorySubsystem::subsystem>(                                         \
        "gpu_memory." key ".priority", label " priority",                                                                               \
        "Higher values take precedence for optional detail. Viewport focus breaks ties.",                                               \
        "prefs.gpu_memory." key ".priority")

std::array const schema{
    editor_setting<&EditorPreferences::gpu_timings>("gpu_timings", "Show GPU timings",
                                                    "Shows GPU pass timing in the viewport and diagnostics.", "prefs.timings"),
    editor_setting<&EditorPreferences::distance_unit>("distance_unit", "Distance units", "Displays and edits distances in one fixed unit.",
                                                      "prefs.distance_unit", {}, core::SettingChoices(distance_unit_names)),
    editor_setting<&EditorPreferences::vsync>("vsync", "V-Sync", "Synchronizes viewport presentation with the display.", "prefs.vsync"),
    editor_setting<&EditorPreferences::frame_limit>("frame_limit", "Editor frame limit", "Limits window presentation. Zero is unlimited.",
                                                    "prefs.cap", "fps",
                                                    core::SettingRange{.minimum = 0.0L, .maximum = EditorPreferences::max_frame_limit}),
    editor_setting<&EditorPreferences::streaming_allocation_limit_mib>(
        "streaming_allocation_limit_mib", "Streaming allocation limit",
        "Limits live mesh page and texture mip ranges across views. Zero removes this extra limit.", "prefs.streaming_allocation_limit",
        "MiB"),
    editor_setting<&EditorPreferences::camera_speed_mps>(
        "camera_speed_mps", "Movement speed", "Sets the base speed of the editor fly camera.", "prefs.speed", "m/s",
        core::SettingRange{.minimum = 0.0L, .maximum = std::numeric_limits<float>::max(), .include_minimum = false}),
    editor_setting<&EditorPreferences::ui_family>("ui_family", "Interface font family",
                                                  "Selects the primary installed DirectWrite family for editor text. Empty uses Segoe UI.",
                                                  "prefs.appearance.family", {}, {}, &validate_font_family_setting),
    editor_setting<&EditorPreferences::ui_code_family>(
        "ui_code_family", "Code font family",
        "Selects an optional installed family for logs and identifiers. Empty inherits the interface family.",
        "prefs.appearance.code_family", {}, {}, &validate_font_family_setting),
    editor_setting<&EditorPreferences::ui_text_scale>(
        "ui_text_scale", "Interface text scale", "Scales logical editor typography before OS text scaling and monitor DPI.",
        "prefs.appearance.text_scale", "%", core::SettingRange{.minimum = 50.0L, .maximum = 200.0L}),
    editor_setting<&EditorPreferences::ui_density>("ui_density", "Interface density",
                                                   "Sets spacing and minimum row targets without shrinking text.",
                                                   "prefs.appearance.density", {}, core::SettingChoices(ui_density_names)),
    editor_setting<&EditorPreferences::ui_control_weight>(
        "ui_control_weight", "Control font weight", "Sets numeric OpenType weight for buttons, fields, tabs and Inspector rows.",
        "prefs.appearance.control_weight", {}, core::SettingRange{.minimum = 100.0L, .maximum = 900.0L}),
    editor_setting<&EditorPreferences::ui_heading_weight>(
        "ui_heading_weight", "Heading font weight", "Sets numeric OpenType weight for panel and section headings.",
        "prefs.appearance.heading_weight", {}, core::SettingRange{.minimum = 100.0L, .maximum = 900.0L}),
    editor_setting<&EditorPreferences::ui_width>("ui_width", "Font width axis",
                                                 "Uses default width or requests an OpenType wdth coordinate when supported by the family.",
                                                 "prefs.appearance.width", {}, {}, &validate_ui_width_setting),
    editor_setting<&EditorPreferences::ui_optical_mode>("ui_optical_mode", "Optical sizing",
                                                        "Controls DirectWrite automatic or fixed OpenType opsz axis selection.",
                                                        "prefs.appearance.optical_mode", {}, core::SettingChoices(ui_optical_mode_names)),
    editor_setting<&EditorPreferences::ui_optical_points>(
        "ui_optical_points", "Fixed optical size", "Point size passed to opsz when Optical sizing is Fixed.",
        "prefs.appearance.optical_points", "pt", core::SettingRange{.minimum = 4.0L, .maximum = 144.0L}),
    editor_setting<&EditorPreferences::gpu_memory_backing_limit_mib>(
        "gpu_memory_backing_limit_mib", "Physical backing limit",
        "Caps total managed GPU memory backing for the device, including unused pool capacity. Zero uses the device budget.",
        "prefs.gpu_memory.backing_limit", "MiB"),
    TAJS_GPU_MEMORY_SETTINGS(General, "general", "General"),
    TAJS_GPU_MEMORY_SETTINGS(Upload, "upload", "Upload staging"),
    TAJS_GPU_MEMORY_SETTINGS(Readback, "readback", "Readback"),
    TAJS_GPU_MEMORY_SETTINGS(Presentation, "presentation", "Presentation"),
    TAJS_GPU_MEMORY_SETTINGS(UserInterface, "ui", "UI"),
    TAJS_GPU_MEMORY_SETTINGS(Geometry, "geometry", "Geometry"),
    TAJS_GPU_MEMORY_SETTINGS(Materials, "materials", "Materials"),
    TAJS_GPU_MEMORY_SETTINGS(Scene, "scene", "Scene"),
    TAJS_GPU_MEMORY_SETTINGS(RayTracing, "ray_tracing", "Ray tracing"),
    TAJS_GPU_MEMORY_SETTINGS(FrameTargets, "frame_targets", "Frame targets"),
    TAJS_GPU_MEMORY_SETTINGS(Visibility, "visibility", "Visibility"),
    TAJS_GPU_MEMORY_SETTINGS(Shadows, "shadows", "Shadows"),
    TAJS_GPU_MEMORY_SETTINGS(IndirectLighting, "indirect_lighting", "Indirect lighting"),
    TAJS_GPU_MEMORY_SETTINGS(Reconstruction, "reconstruction", "Reconstruction"),
    TAJS_GPU_MEMORY_SETTINGS(Diagnostics, "diagnostics", "Diagnostics"),
    TAJS_GPU_MEMORY_SETTINGS(MeshPages, "mesh_pages", "Mesh pages"),
    editor_setting<&WorkspacePreferences::left_dock_width>("left_dock_width", "Left dock width", "Width of the left dock.", {}, "DIP",
                                                           layout_range),
    editor_setting<&WorkspacePreferences::right_dock_width>("right_dock_width", "Right dock width", "Width of the right dock.", {}, "DIP",
                                                            layout_range),
    editor_setting<&WorkspacePreferences::drawer_height>("drawer_height", "Drawer height", "Height of the bottom dock.", {}, "DIP",
                                                         layout_range),
    editor_setting<&WorkspacePreferences::starred_outputs>("starred_outputs", "Starred outputs",
                                                           "Favorite viewport outputs by capture name."),
    editor_setting<&WorkspacePreferences::dock_tab_order>("dock_tab_order", "Dock tab order",
                                                          "Preserves the user-arranged panel tab order.", {}, {},
                                                          core::SettingRange{.minimum = 0.0L, .maximum = 119.0L}),
    editor_setting<&WorkspacePreferences::outliner_visible>("outliner_visible", "Outliner visibility",
                                                            "Keeps the Outliner visible between editor sessions."),
    editor_setting<&WorkspacePreferences::details_visible>("details_visible", "Details visibility",
                                                           "Keeps the Details panel visible between editor sessions."),
    editor_setting<&WorkspacePreferences::assets_visible>("assets_visible", "Content visibility",
                                                          "Keeps the Content panel visible between editor sessions."),
    editor_setting<&WorkspacePreferences::output_log_visible>("output_log_visible", "Output Log visibility",
                                                              "Keeps the Output Log visible between editor sessions."),
    editor_setting<&WorkspacePreferences::diagnostics_visible>("diagnostics_visible", "Diagnostics visibility",
                                                               "Keeps Diagnostics visible between editor sessions."),
    editor_setting<&WorkspacePreferences::outliner_dock>("outliner_dock", "Outliner dock", "Dock containing the Outliner.", {}, {},
                                                         core::SettingChoices(dock_sides)),
    editor_setting<&WorkspacePreferences::details_dock>("details_dock", "Details dock", "Dock containing the Details panel.", {}, {},
                                                        core::SettingChoices(dock_sides)),
    editor_setting<&WorkspacePreferences::content_dock>("content_dock", "Content dock", "Dock containing the Content panel.", {}, {},
                                                        core::SettingChoices(dock_sides)),
    editor_setting<&WorkspacePreferences::output_log_dock>("output_log_dock", "Output Log dock", "Dock containing the Output Log.", {}, {},
                                                           core::SettingChoices(dock_sides)),
    editor_setting<&WorkspacePreferences::diagnostics_dock>("diagnostics_dock", "Diagnostics dock", "Dock containing Diagnostics.", {}, {},
                                                            core::SettingChoices(dock_sides)),
    editor_setting<&WorkspacePreferences::left_dock_tab>("left_dock_tab", "Left active tab", "Active panel in the left dock.", {}, {},
                                                         core::SettingChoices(dock_panels)),
    editor_setting<&WorkspacePreferences::right_dock_tab>("right_dock_tab", "Right active tab", "Active panel in the right dock.", {}, {},
                                                          core::SettingChoices(dock_panels)),
    editor_setting<&WorkspacePreferences::bottom_dock_tab>("bottom_dock_tab", "Bottom active tab", "Active panel in the bottom dock.", {},
                                                           {}, core::SettingChoices(dock_panels))};
#undef TAJS_GPU_MEMORY_SETTINGS

constexpr std::uint64_t bytes_per_mib = 1ULL << 20U;

std::uint64_t allocation_limit_bytes(unsigned const limit_mib) {
    return limit_mib == 0U ? std::numeric_limits<std::uint64_t>::max() : limit_mib * bytes_per_mib;
}

[[noreturn]] void throw_file_error(char const* operation, std::filesystem::path const& path, DWORD error) {
    throw std::filesystem::filesystem_error(operation, path, std::error_code(static_cast<int>(error), std::system_category()));
}

std::filesystem::path local_app_data() {
    DWORD const capacity = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0UL);
    if (capacity == 0UL) {
        throw std::runtime_error("LOCALAPPDATA is unavailable for editor preferences.");
    }

    std::wstring app_data(capacity, L'\0');
    DWORD const  length = GetEnvironmentVariableW(L"LOCALAPPDATA", app_data.data(), capacity);
    if (length == 0UL || length >= capacity) {
        throw std::runtime_error("Could not read LOCALAPPDATA for editor preferences.");
    }
    app_data.resize(length);
    return {app_data};
}

void validate_editor_setting(EditorSetting const& setting, core::SettingValue const& value) {
    core::validate_setting_value(setting, value);
    if (setting.validate != nullptr) {
        setting.validate(value);
    }
}

bool store_editor_preferences(std::filesystem::path const& path, EditorPreferences const& preferences, bool replace);
} // namespace

std::optional<float> parse_ui_width_axis(std::string_view const value) {
    auto const trimmed = trim(value);
    if (trimmed == "default") {
        return std::nullopt;
    }
    if (trimmed.empty()) {
        return std::nullopt;
    }
    float      axis = 0.F;
    auto const end = trimmed.data() + trimmed.size();
    auto const [ptr, ec] = std::from_chars(trimmed.data(), end, axis);
    if (ec != std::errc{} || ptr != end || !std::isfinite(axis) || axis < 25.F || axis > 200.F) {
        return std::nullopt;
    }
    return axis;
}

bool valid_ui_width_setting(std::string_view const value) {
    auto const trimmed = trim(value);
    if (trimmed == "default") {
        return true;
    }
    if (trimmed.empty()) {
        return false;
    }
    float      axis = 0.F;
    auto const end = trimmed.data() + trimmed.size();
    auto const [ptr, ec] = std::from_chars(trimmed.data(), end, axis);
    return ec == std::errc{} && ptr == end && std::isfinite(axis) && axis >= 25.F && axis <= 200.F;
}

std::uint64_t EditorPreferences::streaming_allocation_limit_bytes() const { return allocation_limit_bytes(streaming_allocation_limit_mib); }

graphics::ResidencyPolicy EditorPreferences::residency_policy() const {
    graphics::ResidencyPolicy policy{.backing_limit_bytes = allocation_limit_bytes(gpu_memory_backing_limit_mib)};
    for (std::size_t index = 0; index < gpu_memory_budgets.size(); ++index) {
        auto const& preference = gpu_memory_budgets[index];
        policy.budgets[index] = {.soft_bytes = preference.soft_target_mib * bytes_per_mib,
                                 .hard_bytes = allocation_limit_bytes(preference.hard_ceiling_mib),
                                 .priority = preference.priority};
    }
    return policy;
}

ui::TypographyProfile EditorPreferences::typography_profile() const {
    ui::TypographyProfile profile{};
    if (!ui_family.empty()) {
        try {
            profile.interface_families.push_back(utf8_to_wide_checked(ui_family, "Interface font family"));
        } catch (std::invalid_argument const&) {
        }
    }
    if (!ui_code_family.empty()) {
        try {
            profile.code_families.push_back(utf8_to_wide_checked(ui_code_family, "Code font family"));
        } catch (std::invalid_argument const&) {
        }
    }
    float const scale_pct = std::isfinite(ui_text_scale) ? std::clamp(ui_text_scale, 50.F, 200.F) : 100.F;
    profile.text_scale = scale_pct * 0.01F;
    profile.density = ui_density;
    profile.optical = ui_optical_mode;
    if (ui_optical_mode == ui::OpticalMode::Fixed) {
        float const pts = std::isfinite(ui_optical_points) ? std::clamp(ui_optical_points, 4.F, 144.F) : 10.5F;
        profile.fixed_optical_points = pts;
    }
    profile.width_axis = parse_ui_width_axis(ui_width);
    unsigned const control_w = std::clamp(ui_control_weight, 100U, 900U);
    if (control_w != 400U) {
        profile.role_override(ui::TextRole::Control) = ui::RoleOverride{.weight = control_w};
        if (profile.code_families.empty()) {
            profile.role_override(ui::TextRole::Code) = ui::RoleOverride{.weight = control_w};
        }
    }
    unsigned const heading_w = std::clamp(ui_heading_weight, 100U, 900U);
    if (heading_w != 600U) {
        profile.role_override(ui::TextRole::Heading) = ui::RoleOverride{.weight = heading_w};
    }
    return profile;
}

bool EditorPreferences::appearance_is_default() const noexcept {
    EditorPreferences const defaults{};
    return ui_family == defaults.ui_family && ui_code_family == defaults.ui_code_family && ui_text_scale == defaults.ui_text_scale &&
           ui_density == defaults.ui_density && ui_control_weight == defaults.ui_control_weight &&
           ui_heading_weight == defaults.ui_heading_weight && ui_width == defaults.ui_width &&
           ui_optical_mode == defaults.ui_optical_mode && ui_optical_points == defaults.ui_optical_points;
}

void EditorPreferences::reset_appearance() {
    EditorPreferences const defaults{};
    ui_family = defaults.ui_family;
    ui_code_family = defaults.ui_code_family;
    ui_text_scale = defaults.ui_text_scale;
    ui_density = defaults.ui_density;
    ui_control_weight = defaults.ui_control_weight;
    ui_heading_weight = defaults.ui_heading_weight;
    ui_width = defaults.ui_width;
    ui_optical_mode = defaults.ui_optical_mode;
    ui_optical_points = defaults.ui_optical_points;
}

std::span<EditorSetting const> editor_setting_schema() { return schema; }

void edit_editor_setting(EditorPreferences& preferences, EditorSetting const& setting, std::optional<std::string_view> value) {
    auto const parsed = value ? core::parse_setting_value(setting, *value) : setting.default_value;
    validate_editor_setting(setting, parsed);
    setting.set(preferences, parsed);
}

std::filesystem::path editor_preferences_path() { return local_app_data() / L"Programs" / L"TajemnikTV" / L"TajsEngine" / L"settings.ini"; }

EditorPreferences load_or_migrate_editor_preferences() {
    auto const path = editor_preferences_path();
    if (!std::filesystem::exists(path)) {
        auto const legacy = local_app_data() / L"TajemnikTV" / L"TajsEngine" / L"settings.ini";
        if (std::filesystem::exists(legacy)) {
            if (auto preferences = load_editor_preferences(legacy); store_editor_preferences(path, preferences, false)) {
                return preferences;
            }
        }
    }
    return load_editor_preferences(path);
}

EditorPreferences load_editor_preferences(std::filesystem::path const& path) {
    if (path.empty()) {
        throw std::invalid_argument("The editor preferences path is empty.");
    }
    EditorPreferences preferences;
    std::ifstream     source(path, std::ios::binary);
    if (!source) {
        std::error_code const open_error(errno, std::generic_category());
        std::error_code       status_error;
        bool const            exists = std::filesystem::exists(path, status_error);
        if (status_error) {
            throw std::filesystem::filesystem_error("Find editor preferences", path, status_error);
        }
        if (!exists) {
            return preferences;
        }
        throw std::filesystem::filesystem_error("Open editor preferences", path,
                                                open_error ? open_error : std::make_error_code(std::errc::io_error));
    }

    auto&       workspace = preferences.workspace;
    bool        swap_sides = false;
    int         outliner_width = workspace.left_dock_width;
    int         details_width = workspace.right_dock_width;
    bool        has_left_dock_width = false;
    bool        has_right_dock_width = false;
    bool        has_outliner_dock = false;
    bool        has_details_dock = false;
    bool        has_drawer_height = false;
    int         old_content_height = workspace.drawer_height;
    int         old_log_height = workspace.drawer_height;
    std::string line;
    bool        first_line = true;
    while (std::getline(source, line)) {
        std::string_view entry = line;
        if (first_line && entry.starts_with("\xEF\xBB\xBF")) {
            entry.remove_prefix(3ULL);
        }
        first_line = false;
        entry = strip_ini_comments(entry);
        if (auto const separator = entry.find('='); separator != std::string_view::npos) {
            auto const key = trim(entry.substr(0ULL, separator));
            auto const decoded = decode_ini_value(entry.substr(separator + 1ULL));
            if (!decoded) {
                continue;
            }
            std::string_view const value = *decoded;
            if (auto const setting = std::ranges::find(schema, key, &EditorSetting::key); setting != schema.end()) {
                auto input = value;
                if (std::holds_alternative<bool>(setting->default_value)) {
                    // Legacy editor files accepted numeric boolean flags.
                    if (input == "1") {
                        input = "true";
                    }
                    if (input == "0") {
                        input = "false";
                    }
                }
                try {
                    edit_editor_setting(preferences, *setting, input);
                    has_left_dock_width = has_left_dock_width || key == "left_dock_width";
                    has_right_dock_width = has_right_dock_width || key == "right_dock_width";
                    has_outliner_dock = has_outliner_dock || key == "outliner_dock";
                    has_details_dock = has_details_dock || key == "details_dock";
                    has_drawer_height = has_drawer_height || key == "drawer_height";
                } catch (std::invalid_argument const&) {
                    // Old INI files can contain obsolete or malformed fields.
                }
            } else if (key.starts_with(binding_key_prefix)) {
                read_key_binding(preferences.keybindings, key.substr(binding_key_prefix.size()), value);
            } else if (key.starts_with(floating_panel_prefix)) {
                auto const panel = std::ranges::find(dock_panels, key.substr(floating_panel_prefix.size()));
                if (panel != dock_panels.end()) {
                    preferences.floating_panels[static_cast<std::size_t>(panel - dock_panels.begin())] = read_floating_panel(value);
                }
            } else if (key == "outliner_width") {
                read_layout_size(value, outliner_width);
            } else if (key == "details_width") {
                read_layout_size(value, details_width);
            } else if (key == "swap_sides") {
                read_boolean(value, swap_sides);
            } else if (key == "assets_height") {
                read_layout_size(value, old_content_height);
            } else if (key == "output_log_height") {
                read_layout_size(value, old_log_height);
            }
        }
    }
    remove_conflicting_bindings(preferences.keybindings);
    if (!has_left_dock_width) {
        workspace.left_dock_width = swap_sides ? details_width : outliner_width;
    }
    if (!has_right_dock_width) {
        workspace.right_dock_width = swap_sides ? outliner_width : details_width;
    }
    if (!has_outliner_dock) {
        workspace.outliner_dock = swap_sides ? DockSide::Right : DockSide::Left;
    }
    if (!has_details_dock) {
        workspace.details_dock = swap_sides ? DockSide::Left : DockSide::Right;
    }
    if (!has_drawer_height) {
        workspace.drawer_height = workspace.output_log_visible ? old_log_height : old_content_height;
    }
    if (source.bad() || !source.eof()) {
        throw std::filesystem::filesystem_error("Read editor preferences", path, std::make_error_code(std::errc::io_error));
    }
    return preferences;
}

namespace {
bool store_editor_preferences(std::filesystem::path const& path, EditorPreferences const& preferences, bool const replace) {
    if (path.empty()) {
        throw std::invalid_argument("The editor preferences path is empty.");
    }
    std::string contents = "# TajsEngine editor preferences\n";
    for (auto const& setting : schema) {
        auto const value = setting.get(preferences);
        validate_editor_setting(setting, value);
        if (setting.key == "camera_speed_mps" && value == setting.default_value) {
            continue;
        }
        auto const formatted = core::format_setting_value(value);
        contents += std::format("{}={}\n", setting.key, encode_ini_value(formatted));
    }

    append_key_bindings(contents, preferences.keybindings);
    for (std::size_t index = 0; index < preferences.floating_panels.size(); ++index) {
        if (auto const bounds = preferences.floating_panels[index]) {
            contents += std::format("{}{}={:.0f},{:.0f},{:.0f},{:.0f}\n", floating_panel_prefix, dock_panels[index], bounds->x, bounds->y,
                                    bounds->width, bounds->height);
        }
    }

    if (!std::in_range<DWORD>(contents.size())) {
        throw std::length_error("Editor preferences are too large to write.");
    }
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path());
    }

    static std::atomic<std::uint64_t> temp_sequence{0ULL};
    std::filesystem::path             temporary;
    HANDLE                            file = INVALID_HANDLE_VALUE;
    for (unsigned attempt = 0U; attempt < 16U; ++attempt) {
        temporary = path;
        temporary += L"." + std::to_wstring(GetCurrentProcessId()) + L"." +
                     std::to_wstring(temp_sequence.fetch_add(1ULL, std::memory_order_relaxed)) + L".tmp";
        file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0UL, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            break;
        }
        DWORD const error = GetLastError();
        if (error != ERROR_FILE_EXISTS && error != ERROR_ALREADY_EXISTS) {
            throw_file_error("Create temporary editor preferences", temporary, error);
        }
    }
    if (file == INVALID_HANDLE_VALUE) {
        throw_file_error("Create unique temporary editor preferences", temporary, ERROR_FILE_EXISTS);
    }

    try {
        auto const length = static_cast<DWORD>(contents.size());
        DWORD      written = 0UL;
        if (!WriteFile(file, contents.data(), length, &written, nullptr)) {
            throw_file_error("Write temporary editor preferences", temporary, GetLastError());
        }
        if (written != length) {
            throw_file_error("Write complete editor preferences", temporary, ERROR_WRITE_FAULT);
        }
        if (!FlushFileBuffers(file)) {
            throw_file_error("Flush temporary editor preferences", temporary, GetLastError());
        }
        BOOL const closed = CloseHandle(file);
        file = INVALID_HANDLE_VALUE;
        if (!closed) {
            throw_file_error("Close temporary editor preferences", temporary, GetLastError());
        }
        if (DWORD const move_flags = MOVEFILE_WRITE_THROUGH | (replace ? MOVEFILE_REPLACE_EXISTING : 0UL);
            MoveFileExW(temporary.c_str(), path.c_str(), move_flags) == FALSE) {
            DWORD const error = GetLastError();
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

void save_editor_preferences(std::filesystem::path const& path, EditorPreferences const& preferences) {
    store_editor_preferences(path, preferences, true);
}
} // namespace tajs::editor
