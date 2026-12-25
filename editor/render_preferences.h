#pragma once

#include "engine/core/settings.h"
#include "engine/core/input_event.h"
#include "engine/graphics/memory/gpu_memory.h"
#include "engine/ui/typography.h"
#include "editor/distance_units.h"
#include "editor/editor_commands.h"

#include <array>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace tajs::editor {
enum class DockSide { Left, Right, Bottom };

enum class DockPanel { Outliner, Details, Content, OutputLog, Diagnostics };

struct WorkspacePreferences {
    int         left_dock_width = 224;
    int         right_dock_width = 316;
    int         drawer_height = 228;
    std::string starred_outputs;
    unsigned    dock_tab_order = 0;
    bool        outliner_visible = true;
    bool        details_visible = true;
    bool        assets_visible = false;
    bool        output_log_visible = false;
    bool        diagnostics_visible = false;
    DockSide    outliner_dock = DockSide::Left;
    DockSide    details_dock = DockSide::Right;
    DockSide    content_dock = DockSide::Bottom;
    DockSide    output_log_dock = DockSide::Bottom;
    DockSide    diagnostics_dock = DockSide::Bottom;
    DockPanel   left_dock_tab = DockPanel::Outliner;
    DockPanel   right_dock_tab = DockPanel::Details;
    DockPanel   bottom_dock_tab = DockPanel::Content;

    bool operator==(WorkspacePreferences const&) const = default;
};

struct GpuMemoryBudgetPreference {
    unsigned soft_target_mib = 0;
    unsigned hard_ceiling_mib = 0;
    unsigned priority = 0;

    bool operator==(GpuMemoryBudgetPreference const&) const = default;
};

struct EditorPreferences {
    static constexpr float                                                         default_camera_speed_mps = 4;
    static constexpr unsigned                                                      max_frame_limit = 1000;
    bool                                                                           gpu_timings = true;
    DistanceUnit                                                                   distance_unit = DistanceUnit::Meters;
    bool                                                                           vsync = true;
    unsigned                                                                       frame_limit = 0;
    unsigned                                                                       streaming_allocation_limit_mib = 0;
    unsigned                                                                       gpu_memory_backing_limit_mib = 0;
    std::array<GpuMemoryBudgetPreference, graphics::memory_subsystem_names.size()> gpu_memory_budgets{};
    float                                                                          camera_speed_mps = default_camera_speed_mps;
    std::string                                                                    ui_family{};
    std::string                                                                    ui_code_family{};
    float                                                                          ui_text_scale = 100.F;
    ui::Density                                                                    ui_density = ui::Density::Standard;
    unsigned                                                                       ui_control_weight = 400U;
    unsigned                                                                       ui_heading_weight = 600U;
    std::string                                                                    ui_width = "default";
    ui::OpticalMode                                                                ui_optical_mode = ui::OpticalMode::Default;
    float                                                                          ui_optical_points = 10.5F;
    WorkspacePreferences                                                           workspace;
    std::array<std::optional<core::Rect>, 5>                                       floating_panels;
    KeyBindings                                                                    keybindings;

    [[nodiscard]] std::uint64_t streaming_allocation_limit_bytes() const;
    [[nodiscard]] graphics::ResidencyPolicy residency_policy() const;
    [[nodiscard]] ui::TypographyProfile typography_profile() const;
    [[nodiscard]] bool appearance_is_default() const noexcept;
    void reset_appearance();
    bool operator==(EditorPreferences const&) const = default;
};

struct EditorSetting : core::SettingDefinition {
    core::SettingValue (*get)(EditorPreferences const& preferences);
    void (*set)(EditorPreferences& preferences, core::SettingValue const& value);
    // A presentation key identifies settings exposed in the Editor Preferences dialog.
    std::string_view     presentation_key{};
    core::SettingChoices choice_labels{};
    void (*validate)(core::SettingValue const& value) = nullptr;
};

[[nodiscard]] std::optional<float> parse_ui_width_axis(std::string_view value);
[[nodiscard]] bool valid_ui_width_setting(std::string_view value);
std::span<EditorSetting const> editor_setting_schema();
void edit_editor_setting(EditorPreferences& preferences, EditorSetting const& setting, std::optional<std::string_view> value);
std::filesystem::path editor_preferences_path();
EditorPreferences load_editor_preferences(std::filesystem::path const& path);
EditorPreferences load_or_migrate_editor_preferences();
void save_editor_preferences(std::filesystem::path const& path, EditorPreferences const& preferences);
} // namespace tajs::editor
