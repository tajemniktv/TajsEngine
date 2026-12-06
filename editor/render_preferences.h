#pragma once

#include "engine/core/settings.h"

#include <filesystem>

namespace tajs::editor
    {
    enum class DockSide { Left, Right, Bottom };

    enum class DockPanel { Outliner, Details, Content };

    struct WorkspacePreferences
        {
        int       left_dock_width    = 224;
        int       right_dock_width   = 316;
        int       assets_height      = 208;
        int       output_log_height  = 228;
        bool      outliner_visible   = true;
        bool      details_visible    = true;
        bool      assets_visible     = false;
        bool      output_log_visible = false;
        bool      scene_settings     = false;
        DockSide  outliner_dock      = DockSide::Left;
        DockSide  details_dock       = DockSide::Right;
        DockSide  content_dock       = DockSide::Bottom;
        DockPanel left_dock_tab      = DockPanel::Outliner;
        DockPanel right_dock_tab     = DockPanel::Details;

        bool operator==(WorkspacePreferences const &) const = default;
        };

    struct EditorPreferences
        {
        static constexpr float    default_camera_speed_mps = 4;
        static constexpr unsigned max_frame_limit          = 1000;
        bool                      gpu_timings              = true;
        bool                      always_meters            = false;
        bool                      realtime_viewport        = true;
        bool                      vsync                    = true;
        unsigned                  frame_limit              = 0;
        float                     camera_speed_mps         = default_camera_speed_mps;
        WorkspacePreferences      workspace;
        };

    struct EditorSetting : core::SettingDefinition
        {
        core::SettingValue (* get)(EditorPreferences const & preferences);
        void (*               set)(EditorPreferences & preferences, core::SettingValue const & value);
        // A presentation key identifies settings exposed in the Editor Preferences dialog.
        std::string_view      presentation_key{};
        };

    std::span <EditorSetting const> editor_setting_schema();
    void                            edit_editor_setting(
            EditorPreferences &              preferences,
            EditorSetting const &            setting,
            std::optional <std::string_view> value
            );
    std::filesystem::path editor_preferences_path();
    EditorPreferences     load_editor_preferences(std::filesystem::path const & path);
    EditorPreferences     load_or_migrate_editor_preferences();
    void                  save_editor_preferences(std::filesystem::path const & path, EditorPreferences const & preferences);
    } // namespace tajs::editor
