#pragma once

#include <filesystem>

namespace tajs::editor {

struct EditorPreferences {
    static constexpr float default_camera_speed_mps = 4;
    static constexpr unsigned max_frame_limit = 1000;
    bool gpu_timings = true;
    bool always_meters = false;
    bool realtime_viewport = true;
    bool vsync = true;
    unsigned frame_limit = 0;
    float camera_speed_mps = default_camera_speed_mps;
};

std::filesystem::path editor_preferences_path();
EditorPreferences load_editor_preferences(const std::filesystem::path &path);
EditorPreferences load_or_migrate_editor_preferences();
void save_editor_preferences(const std::filesystem::path &path, const EditorPreferences &preferences);

} // namespace tajs::editor
